(*
 * Copyright (c) 2015, Facebook, Inc.
 * All rights reserved.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

open Hh_prelude
open Aast
open Typing_defs
open Typing_env_types
open Utils
module Env = Typing_env
module FunUtils = Decl_fun_utils
module Inst = Decl_instantiate
module Phase = Typing_phase
module Subst = Decl_subst

(** This module checks well-formedness of type hints. See .mli file for more. *)

type env = {
  typedef_tparams: Nast.tparam list;
  tenv: Typing_env_types.env;
  in_interface: bool;  (** True while traversing an interface declaration. *)
}

let check_tparams_constraints env use_pos tparams targs =
  (* If there is an arity mismatch, we have already emitted an error,
   * so let's not bother checking the constraints.
   * E.g. what would it mean to check C<D>
   * if definition is class C<T1 as I<T2>, T2 as J>
   *)
  if List.length tparams = List.length targs then
    let ety_env : expand_env =
      { empty_expand_env with substs = Subst.make_locl tparams targs }
    in
    Phase.check_tparams_constraints ~use_pos ~ety_env env tparams
  else
    (env, None)

let loclty_of_hint
    ?(visibility_behavior = Never_expand_newtype) unchecked_tparams env h =
  let hint_pos = fst h in
  let decl_ty = Decl_hint.hint env.decl_env h in
  let unchecked_tparams =
    List.map
      unchecked_tparams
      ~f:(Decl_hint.aast_tparam_to_decl_tparam env.decl_env)
  in
  let tyl =
    List.map unchecked_tparams ~f:(fun t ->
        mk (Reason.witness_from_decl (fst t.tp_name), Typing_defs.make_tany ()))
  in
  let subst = Inst.make_subst unchecked_tparams tyl in
  let decl_ty = Inst.instantiate subst decl_ty in
  let ety_env =
    empty_expand_env_with_on_error
      (Typing_error.Reasons_callback.invalid_type_hint hint_pos)
  in
  let ety_env = { ety_env with visibility_behavior } in
  let ((env, ty_err_opt), locl_ty) = Phase.localize env ~ety_env decl_ty in
  Option.iter ~f:(Typing_error_utils.add_typing_error ~env) ty_err_opt;
  (env, hint_pos, locl_ty)

let check_hrefinement unchecked_tparams env h rl =
  let (env, _, locl_ty) = loclty_of_hint unchecked_tparams env h in
  match get_node locl_ty with
  | Tclass (cls_id, _, _) ->
    let get_class_const =
      match Env.get_class env (snd cls_id) with
      | Decl_entry.Found cls -> begin
        fun const_sid ->
          match Env.get_typeconst env cls (snd const_sid) with
          | Some ttc -> `Found ttc
          | None -> `Missing
      end
      | _ -> (fun _ -> `Skip)
    in
    let check_ref r =
      let (const_sid, is_ctx) =
        match r with
        | Rctx (sid, _) -> (sid, true)
        | Rtype (sid, _) -> (sid, false)
      in
      let on_error =
        Typing_error.Reasons_callback.invalid_class_refinement (fst const_sid)
      in
      match get_class_const const_sid with
      | `Skip -> None
      | `Found ttc when Bool.(ttc.ttc_is_ctx = is_ctx) -> None
      | `Missing ->
        Some
          Typing_error.(
            apply_reasons ~on_error
            @@ Secondary.Missing_class_constant
                 {
                   pos = fst cls_id;
                   class_name = snd cls_id;
                   const_name = snd const_sid;
                 })
      | `Found ttc ->
        let kind_str is_ctx =
          if is_ctx then
            "ctx"
          else
            "type"
        in
        let correct_kind = kind_str ttc.ttc_is_ctx in
        let wrong_kind = kind_str is_ctx in
        Some
          Typing_error.(
            apply_reasons ~on_error
            @@ Secondary.Invalid_refined_const_kind
                 {
                   pos = fst cls_id;
                   class_name = snd cls_id;
                   const_name = snd const_sid;
                   correct_kind;
                   wrong_kind;
                 })
    in
    List.iter rl ~f:(fun r ->
        Option.iter ~f:(Typing_error_utils.add_typing_error ~env) (check_ref r))
  | _ -> ()

(** Mostly check constraints on type parameters. *)
let check_happly unchecked_tparams env h =
  let (env, hint_pos, locl_ty) = loclty_of_hint unchecked_tparams env h in
  let (env, ty_err_opt) =
    match get_node locl_ty with
    | Tnewtype (name, targs, _)
    | Tclass ((_, name), _, targs) ->
      let tparams = Env.get_class_or_typedef_tparams env name in
      check_tparams_constraints env hint_pos tparams targs
    | _ -> (env, None)
  in
  Option.iter ~f:(Typing_error_utils.add_typing_error ~env) ty_err_opt;
  env

let check_shape_splat_hint env p h =
  let (tenv, hint_pos, locl_ty) =
    loclty_of_hint
      ~visibility_behavior:Expand_visible_newtype_only
      env.typedef_tparams
      env.tenv
      h
  in
  (* The top shape(mixed...) *)
  let cstr_ty =
    let reason = Reason.witness p in
    let top = Typing_make_type.top_shape reason in
    Typing_make_type.locl_like reason top
  in
  let (_env, err) =
    Typing_generic_constraint.check_tparams_constraint
      tenv
      ~use_pos:hint_pos
      Ast_defs.Constraint_as
      ~cstr_ty
      locl_ty
  in
  err

let check_tuple_splat_hint env p h =
  (* It's important that we pass tenv down to subtyping
   * because tpenv might have been updated during localization *)
  let (tenv, hint_pos, locl_ty) =
    loclty_of_hint
      ~visibility_behavior:Expand_visible_newtype_only
      env.typedef_tparams
      env.tenv
      h
  in
  (* The top tuple (mixed...) *)
  let cstr_ty =
    mk
      ( Reason.witness p,
        Ttuple
          {
            t_required = [];
            t_optional = [];
            t_extra = Tvariadic (Typing_make_type.mixed (Reason.witness p));
          } )
  in
  let (_env, err) =
    Typing_generic_constraint.check_tparams_constraint
      tenv
      ~use_pos:hint_pos
      Ast_defs.Constraint_as
      ~cstr_ty
      locl_ty
  in
  Option.to_list err

let union_intersection_type_hints_enabled env =
  let tcopt = Env.get_tcopt env in
  tcopt.Global_options.po.Parser_options.union_intersection_type_hints
  || Typechecker_options.is_unstable_feature_enabled
       tcopt
       "union_intersection_type_hints"

(** Whether [ty] contains a union requiring union/intersection type hints.
    This is intentionally narrower than [Typing_defs.is_denotable]: localized
    source hints such as [~T] and open [shape(...)] contain internal
    representations that are not themselves denotable. *)
let rec contains_non_denotable_union env ty =
  let (_, env, ty) = Typing_utils.strip_supportdyn env ty in
  match Typing_defs.get_node ty with
  | Tunion tys -> begin
    (* Localized like types are unions containing dynamic. Check the type below
       the like rather than rejecting the representation of the like itself. *)
    match Typing_dynamic_utils.try_strip_dynamic_from_union env tys with
    | Some (_, []) -> false
    | Some (_, [ty]) -> contains_non_denotable_union env ty
    | Some (_, tys) ->
      let ty = Typing_make_type.union (Typing_defs.get_reason ty) tys in
      not (Typing_defs.is_denotable ty)
    | None -> not (Typing_defs.is_denotable ty)
  end
  | Tclass (_, _, tys)
  | Tintersection tys ->
    List.exists tys ~f:(contains_non_denotable_union env)
  | Ttuple { t_required; t_optional; t_extra } ->
    List.exists t_required ~f:(contains_non_denotable_union env)
    || List.exists t_optional ~f:(contains_non_denotable_union env)
    || begin
         match t_extra with
         | Tsplat ty
         | Tvariadic ty ->
           contains_non_denotable_union env ty
       end
  | Tvec_or_dict (tk, tv) ->
    contains_non_denotable_union env tk || contains_non_denotable_union env tv
  | Taccess (ty, _) -> contains_non_denotable_union env ty
  | Tshape (Shape_simple { s_unknown_value; s_fields; _ }) ->
    contains_non_denotable_union env s_unknown_value
    || Typing_defs.TShapeMap.exists
         (fun _ field ->
           contains_non_denotable_union env field.Typing_defs.sft_ty)
         s_fields
  | Tshape (Shape_splat { ss_elems }) ->
    List.exists ss_elems ~f:(contains_non_denotable_union env)
  | Tfun { ft_params; ft_ret; _ } ->
    contains_non_denotable_union env ft_ret
    || List.exists ft_params ~f:(fun param ->
           contains_non_denotable_union env param.Typing_defs.fp_type)
  | Toption ty
  | Tclass_ptr ty ->
    contains_non_denotable_union env ty
  | Tnonnull
  | Tdynamic _
  | Tprim _
  | Tnewtype _
  | Tgeneric _
  | Tneg _
  | Tany _
  | Tvar _
  | Tdependent _
  | Tlabel _ ->
    false

(** Reject non-denotable union field types produced by a shape splat. *)
let shape_splat_field_denotability_errors
    (env : Typing_env_types.env)
    (claim_pos : Pos.t)
    hint
    (ty : Typing_defs.locl_ty) =
  let hint_has_shape_splat =
    match hint with
    | (_, Hshape { nsi_field_map; _ }) ->
      List.exists nsi_field_map ~f:(function
          | SE_splat _ -> true
          | SE_field _ -> false)
    | _ -> false
  in
  if (not (union_intersection_type_hints_enabled env)) && hint_has_shape_splat
  then
    (* Shape normalization can only produce simple shapes, shape splats, union
       intersection, a single type param / newtype or any of those wrapped in
       supportdyn so the traversal is limited to those cases *)
    let rec collect env ty acc =
      let (_, env, ty) = Typing_utils.strip_supportdyn env ty in
      match Typing_defs.get_node ty with
      | Tshape (Shape_simple { s_fields; _ }) ->
        Typing_defs.TShapeMap.fold
          (fun field field_ty acc ->
            let sft_ty = field_ty.Typing_defs.sft_ty in
            if contains_non_denotable_union env sft_ty then
              Typing_error.Primary.Shape_splat.
                {
                  label = Typing_defs.TShapeField.name field;
                  pos = Typing_defs.TShapeField.pos field;
                  ty = sft_ty;
                }
              :: acc
            else
              acc)
          s_fields
          acc
      | Tshape (Shape_splat { ss_elems = tys })
      | Tunion tys
      | Tintersection tys ->
        List.fold tys ~init:acc ~f:(fun acc ty -> collect env ty acc)
      | _ -> acc
    in
    match collect env ty [] with
    | [] -> []
    | fields_rev ->
      let fields = List.rev fields_rev in
      [
        Typing_error.(
          primary
          @@ Primary.Shape_splat
               (Primary.Shape_splat.Non_denotable_shape_splat_fields
                  { pos = claim_pos; fields }));
      ]
  else
    []

(** Check every shape splat in a callable type hint. Nested function hints are
    traversed completely because both their parameter and return types can
    construct non-denotable unions. *)
let rec callable_hint_shape_splat_field_denotability_errors
    env ((pos, hint_) as hint : hint) =
  let check_hint = callable_hint_shape_splat_field_denotability_errors in
  let check_hints env = List.concat_map ~f:(check_hint env) in
  match hint_ with
  | Hshape { nsi_field_map; _ }
    when List.exists nsi_field_map ~f:(function
             | SE_splat _ -> true
             | SE_field _ -> false) ->
    (* Check the normalized outer shape rather than its nested splats: a later
       field or splat can overwrite a non-denotable field from an inner shape. *)
    let ((tenv, _), ty) =
      Phase.localize_hint_no_subst env.tenv ~ignore_errors:true hint
    in
    shape_splat_field_denotability_errors tenv pos hint ty
  | Hshape { nsi_field_map; nsi_unknown_fields_type; _ } ->
    List.concat_map nsi_field_map ~f:(function
        | SE_field { sfi_hint; _ }
        | SE_splat sfi_hint
        -> check_hint env sfi_hint)
    @ Option.value_map nsi_unknown_fields_type ~default:[] ~f:(check_hint env)
  | Hfun
      {
        hf_tparams;
        hf_param_tys;
        hf_variadic_ty;
        hf_named_variadic_ty;
        hf_return_ty;
        _;
      } ->
    let tparams = List.map hf_tparams ~f:Aast_defs.tparam_of_hint_tparam in
    let (tenv, _) =
      Phase.localize_and_add_ast_generic_parameters_and_where_constraints
        env.tenv
        ~ignore_errors:true
        tparams
        []
    in
    let env = { env with tenv } in
    check_hints env hf_param_tys
    @ Option.value_map hf_variadic_ty ~default:[] ~f:(check_hint env)
    @ Option.value_map hf_named_variadic_ty ~default:[] ~f:(check_hint env)
    @ check_hint env hf_return_ty
  | Htuple { tup_required; tup_extra } ->
    check_hints env tup_required
    @ begin
        match tup_extra with
        | Hextra { tup_optional; tup_variadic } ->
          check_hints env tup_optional
          @ Option.value_map tup_variadic ~default:[] ~f:(check_hint env)
        | Hsplat hint -> check_hint env hint
      end
  | Hrefinement (root, refinements) ->
    let refinement_errors =
      List.concat_map refinements ~f:(function
          | Rctx (_, CRexact hint)
          | Rtype (_, TRexact hint) ->
            check_hint env hint
          | Rctx (_, CRloose { cr_lower; cr_upper }) ->
            Option.value_map cr_lower ~default:[] ~f:(check_hint env)
            @ Option.value_map cr_upper ~default:[] ~f:(check_hint env)
          | Rtype (_, TRloose { tr_lower; tr_upper }) ->
            check_hints env tr_lower @ check_hints env tr_upper)
    in
    check_hint env root @ refinement_errors
  | Hvec_or_dict (key, value) ->
    Option.value_map key ~default:[] ~f:(check_hint env) @ check_hint env value
  | Happly (_, hints)
  | Hunion hints
  | Hintersection hints ->
    check_hints env hints
  | Haccess (root, _) -> check_hint env root
  | Hclass_ptr (_, hint)
  | Hoption hint
  | Hsoft hint
  | Hlike hint ->
    check_hint env hint
  | Hmixed
  | Hwildcard
  | Hnonnull
  | Hprim _
  | Hthis
  | Habstr _
  | Hdynamic
  | Hnothing
  | Hfun_context _
  | Hvar _ ->
    []

let callable_type_hint_shape_splat_field_denotability_errors env type_hint =
  if union_intersection_type_hints_enabled env.tenv then
    []
  else
    Option.value_map
      (hint_of_type_hint type_hint)
      ~default:[]
      ~f:(callable_hint_shape_splat_field_denotability_errors env)

let rec context_hint ?(in_signature = true) env (p, h) =
  Typing_type_integrity.check_context_hint_integrity
    ~in_signature
    env.tenv
    (p, h);
  hint_ ~in_signature ~report_redundant_shape_splat:true env p h

and hint_ ~in_signature ~report_redundant_shape_splat env p h_ =
  let hint env (p, h) =
    hint_ ~in_signature ~report_redundant_shape_splat env p h
  in
  let hint_opt env = Option.value_map ~f:(hint env) ~default:[] in
  let hints env xs = List.concat_map xs ~f:(hint env) in
  match h_ with
  | Hmixed
  | Hwildcard
  | Hnonnull
  | Hprim _
  | Hthis
  | Haccess _
  | Habstr _
  | Hdynamic
  | Hnothing ->
    []
  | Hoption (_, Hprim Tnull) ->
    Lint.option_null p;
    []
  | Hoption (_, Hprim Tvoid) ->
    [
      Typing_error.(
        primary @@ Primary.Option_return_only_typehint { pos = p; kind = `void });
    ]
  | Hoption (_, Hprim Tnoreturn) ->
    [
      Typing_error.(
        primary
        @@ Primary.Option_return_only_typehint { pos = p; kind = `noreturn });
    ]
  | Hoption (_, Hmixed) ->
    Lint.option_mixed p;
    []
  | Hvec_or_dict (ty1, ty2) -> hint_opt env ty1 @ hint env ty2
  | Hunion hl
  | Hintersection hl ->
    hints env hl
  | Htuple { tup_required; tup_extra } ->
    hints env tup_required
    @ begin
        match tup_extra with
        | Hextra { tup_optional; tup_variadic } ->
          hints env tup_optional @ hint_opt env tup_variadic
        | Hsplat h -> hint env h @ check_tuple_splat_hint env p h
      end
  | Hclass_ptr (_, h)
  | Hoption h
  | Hsoft h
  | Hlike h ->
    hint env h
  | Hfun
      {
        hf_is_readonly = _;
        hf_tparams;
        hf_param_tys = hl;
        hf_param_info;
        hf_variadic_ty = variadic_hint;
        hf_named_variadic_ty = named_variadic_hint;
        hf_ctxs;
        hf_return_ty = h;
        hf_is_readonly_return = _;
      } ->
    let splat_err =
      match (List.rev hl, List.rev hf_param_info) with
      | (h :: _, Some { hfparam_splat = Some Ast_defs.Splat; _ } :: _) ->
        check_tuple_splat_hint env p h
      | _ -> []
    in
    (* Bind any type parameters bound in the function hint and check the hint *)
    let env =
      let tparams = List.map hf_tparams ~f:Aast_defs.tparam_of_hint_tparam in
      { env with typedef_tparams = tparams @ env.typedef_tparams }
    in
    hints env hl
    @ splat_err
    @ hint env h
    @ hint_opt env variadic_hint
    @ hint_opt env named_variadic_hint
    @ contexts_opt env hf_ctxs
    @ List.concat_map hf_tparams ~f:(fun Aast_defs.{ htp_constraints; _ } ->
          List.concat_map htp_constraints ~f:(fun (_, h) -> hint env h))
  | Happly ((p, "\\Tuple"), _)
  | Happly ((p, "\\tuple"), _) ->
    [Typing_error.(wellformedness @@ Primary.Wellformedness.Tuple_syntax p)]
  | Happly (_, hl) as h ->
    let _tenv = check_happly env.typedef_tparams env.tenv (p, h) in
    hints env hl
  | Hrefinement (hr, rl) as h ->
    check_hrefinement env.typedef_tparams env.tenv (p, h) rl;
    let refinement_hints =
      List.fold rl ~init:[] ~f:(fun rl r ->
          match r with
          | Rctx (_, CRexact h) -> h :: rl
          | Rctx (_, CRloose { cr_lower = hl; cr_upper = hr }) ->
            Option.to_list hl @ Option.to_list hr @ rl
          | Rtype (_, TRexact h) -> h :: rl
          | Rtype (_, TRloose { tr_lower = hl; tr_upper = hr }) -> hl @ hr @ rl)
    in
    hints env (hr :: refinement_hints)
  | Hshape { nsi_allows_unknown_fields; nsi_field_map; nsi_unknown_fields_type }
    ->
    let fields =
      List.filter_map nsi_field_map ~f:(function
          | SE_field sfi -> Some sfi
          | SE_splat _ -> None)
    in
    (* A splat of a type parameter (`...T`) cannot be flattened into a concrete
       normal form, so it leaves a residual shape splat that relies on the
       (still experimental) shape-splat subtyping. It is therefore gated by
       `shape_splat_type_parameters`, distinct from concrete splats, which are
       admitted at parse time by `shape_splat_concrete`. *)
    let splat_feature_errors =
      if
        Typechecker_options.is_unstable_feature_enabled
          env.tenv.genv.tcopt
          "shape_splat_type_parameters"
      then
        []
      else
        List.filter_map nsi_field_map ~f:(function
            | SE_splat (pos, Habstr name) ->
              Some
                Typing_error.(
                  primary
                  @@ Primary.Gated_by_feature_flag
                       { pos; name; feature = "shape_splat_type_parameters" })
            | SE_field _
            | SE_splat _ ->
              None)
    in
    let (tenv, errors) =
      let get_name sfi = sfi.sfi_name in
      Typing_shapes.check_shape_keys_validity
        env.tenv
        (List.map ~f:get_name fields)
    in
    let env = { env with tenv } in
    let redundant_splat =
      match (nsi_allows_unknown_fields, nsi_field_map) with
      | (false, [SE_splat ((operand_pos, operand_) : hint)]) ->
        Some (operand_pos, operand_)
      | _ -> None
    in
    let rec_errors =
      (* Recursively well-formedness-check both field hints and the operand of
         each splat, so an ill-formed hint inside a splat (undefined class,
         wrong alias arity, unknown generic, ...) is still reported. A splat of
         a bare type parameter (`Habstr`) yields no error here and is instead
         gated above via [splat_feature_errors]. *)
      List.concat_map nsi_field_map ~f:(function
          | SE_field { sfi_hint; _ } -> hint env sfi_hint
          | SE_splat ((operand_pos, operand_) as h) ->
            let errs =
              if Option.is_some redundant_splat then
                hint_
                  ~in_signature
                  ~report_redundant_shape_splat:false
                  env
                  operand_pos
                  operand_
              else
                hint env h
            in
            let err_opt = check_shape_splat_hint env p h in
            Option.value_map err_opt ~default:errs ~f:(fun err -> err :: errs))
    in
    let unknown_fields_errors =
      match nsi_unknown_fields_type with
      | Some h -> hint env h
      | None -> []
    in
    let redundant_splat_errors =
      match (report_redundant_shape_splat, redundant_splat) with
      | (true, Some (operand_pos, operand_)) ->
        [
          Typing_error.(
            wellformedness
            @@ Primary.Wellformedness.Redundant_shape_splat
                 {
                   pos = p;
                   operand_pos;
                   is_dynamic =
                     (match operand_ with
                     | Hdynamic -> true
                     | _ -> false);
                 });
        ]
      | _ -> []
    in
    errors
    @ rec_errors
    @ unknown_fields_errors
    @ splat_feature_errors
    @ redundant_splat_errors
  | Hfun_context _ ->
    (* TODO(coeffects): check if arg is a function type in the locals? *)
    []
  | Hvar _ ->
    (* TODO(coeffects) *)
    []

and contexts env (_, hl) = List.concat_map ~f:(context_hint env) hl

and contexts_opt env = Option.value_map ~default:[] ~f:(contexts env)

let hint
    ?(in_signature = true)
    ?(should_check_package_boundary =
      Typing_error.Primary.Package.(`Yes Symbol))
    env
    (p, h) =
  (* Do not use this one recursively to avoid quadratic runtime! *)
  Typing_type_integrity.check_hint_integrity
    ~in_signature
    ~should_check_package_boundary
    env.tenv
    (p, h);
  hint_ ~in_signature ~report_redundant_shape_splat:true env p h

let hint_opt ?in_signature ?should_check_package_boundary env =
  Option.value_map
    ~default:[]
    ~f:(hint ?in_signature ?should_check_package_boundary env)

let hints ?in_signature env = List.concat_map ~f:(hint ?in_signature env)

(* [should_check_package_boundary] for a type hint given whether this position
   is runtime-enforced. *)
let enforceable_type_alias_check env ~is_enforceable =
  if (not is_enforceable) || env.in_interface then
    `No
  else
    Typing_error.Primary.Package.(`Yes Enforceable_type_alias)

let type_hint ~is_enforceable env th =
  let should_check_package_boundary =
    enforceable_type_alias_check env ~is_enforceable
  in
  Option.value_map
    ~default:[]
    ~f:(hint ~should_check_package_boundary env)
    (hint_of_type_hint th)

let fun_param env param =
  (* Variadic typehints (`T ...$args`) are not enforced at runtime. *)
  let is_enforceable =
    match param.param_info with
    | Aast.Param_variadic -> false
    | Aast.Param_optional _
    | Aast.Param_required ->
      true
  in
  type_hint ~is_enforceable env param.param_type_hint
  @ callable_type_hint_shape_splat_field_denotability_errors
      env
      param.param_type_hint

let fun_params env = List.concat_map ~f:(fun_param env)

let tparam env t =
  List.concat_map t.Aast.tp_constraints ~f:(fun (ck, h) ->
      let should_check_package_boundary =
        match ck with
        | Ast_defs.Constraint_as ->
          enforceable_type_alias_check env ~is_enforceable:true
        | _ -> `No
      in
      hint ~should_check_package_boundary env h)

let tparams env = List.concat_map ~f:(tparam env)

let where_constr env (h1, _, h2) =
  hint env h1 @ hint ~should_check_package_boundary:`No env h2

let where_constrs env = List.concat_map ~f:(where_constr env)

let requirements env = List.concat_map ~f:(fun (h, _kind) -> hint env h)

let check_splat_is_tuple env params =
  match List.rev params with
  | {
      param_splat = Some Ast_defs.Splat;
      param_pos;
      param_type_hint = (_, Some h);
      _;
    }
    :: _ ->
    check_tuple_splat_hint env param_pos h
  | _ -> []

let fun_ tenv f =
  let support_dynamic_type =
    Naming_attributes.mem
      Naming_special_names.UserAttributes.uaSupportDynamicType
      f.f_user_attributes
    || Env.get_support_dynamic_type tenv
  in
  let no_auto_likes =
    Naming_attributes.mem
      Naming_special_names.UserAttributes.uaNoAutoLikes
      f.f_user_attributes
    || Env.get_no_auto_likes tenv
  in
  let add_implicit_upper_bound =
    support_dynamic_type
    && (not no_auto_likes)
    && Typechecker_options.everything_sdt tenv.genv.tcopt
  in

  let (tenv, ty_err_opt) =
    let tparams =
      List.map f.f_tparams ~f:(fun ht_param ->
          (* We have to add the implicit upper bound here *)
          let tparam = Aast_defs.tparam_of_hint_tparam ht_param in
          if
            List.exists
              tparam.tp_user_attributes
              ~f:(fun { ua_name = (_, name); _ } ->
                String.equal
                  name
                  Naming_special_names.UserAttributes.uaNoAutoBound)
            || not add_implicit_upper_bound
          then
            tparam
          else
            let Aast_defs.{ tp_name = (pos, _); tp_constraints; _ } = tparam in
            let hint =
              ( pos,
                Aast_defs.Happly
                  ( (pos, Naming_special_names.Classes.cSupportDyn),
                    [(pos, Hmixed)] ) )
            in
            let tp_constraints =
              (Ast_defs.Constraint_as, hint) :: tp_constraints
            in
            { tparam with tp_constraints })
    in
    Phase.localize_and_add_ast_generic_parameters_and_where_constraints
      tenv
      ~ignore_errors:true
      tparams
      []
  in
  Option.iter ~f:(Typing_error_utils.add_typing_error ~env:tenv) ty_err_opt;
  let env = { typedef_tparams = []; tenv; in_interface = false } in
  let errs =
    FunUtils.check_params ~from_abstract_method:false f.f_params
    @ check_splat_is_tuple env f.f_params
  in
  List.iter ~f:(Typing_error_utils.add_typing_error ~env:tenv) errs;
  let denotability_errors =
    callable_type_hint_shape_splat_field_denotability_errors env f.f_ret
  in
  type_hint ~is_enforceable:true env f.f_ret
  @ fun_params env f.f_params
  @ denotability_errors

let fun_def tenv fd =
  (* Add type parameters to typing environment and localize the bounds
     and where constraints *)
  let (tenv, ty_err_opt) =
    Phase.localize_and_add_ast_generic_parameters_and_where_constraints
      tenv
      ~ignore_errors:true
      fd.fd_tparams
      fd.fd_where_constraints
  in
  Option.iter ~f:(Typing_error_utils.add_typing_error ~env:tenv) ty_err_opt;
  let env = { typedef_tparams = []; tenv; in_interface = false } in
  tparams env fd.fd_tparams
  @ fun_ tenv fd.fd_fun
  @ where_constrs env fd.fd_where_constraints

let enum_opt ?(base_is_enforceable = false) env =
  let f { e_base; e_constraint; _ } =
    let base_check =
      if base_is_enforceable then
        enforceable_type_alias_check env ~is_enforceable:true
      else
        `No
    in
    hint ~should_check_package_boundary:base_check env e_base
    @ hint_opt ~should_check_package_boundary:`No env e_constraint
  in
  Option.value_map ~default:[] ~f

let const env { Aast.cc_type; _ } =
  hint_opt ~should_check_package_boundary:`No env cc_type

let consts env cs = List.concat_map ~f:(const env) cs

let typeconsts env tcs cls_name =
  let get_class_const =
    match Env.get_class env.tenv (snd cls_name) with
    | Decl_entry.Found cls -> begin
      fun const_sid ->
        match Typing_env.get_typeconst env.tenv cls (snd const_sid) with
        | Some ttc -> `Found ttc
        | None -> `Missing
    end
    | _ -> (fun _ -> `Skip)
  in
  let f tconst =
    let should_check_package_boundary =
      let open Typing_error.Primary.Package in
      if not @@ Env.package_allow_all_tconst_violations env.tenv then
        `Yes Type_const
      else
        match get_class_const tconst.c_tconst_name with
        | `Found ttc -> begin
          match ttc.ttc_reifiable with
          | None -> `No
          | Some reifiable_attr_pos ->
            `Yes
              (Reifiable_type_const
                 { reifiable_attr_pos; tconst_name = snd ttc.ttc_name })
        end
        | _ -> `No
    in
    match tconst.c_tconst_kind with
    | TCAbstract { c_atc_as_constraint; c_atc_super_constraint; c_atc_default }
      ->
      hint_opt ~should_check_package_boundary env c_atc_as_constraint
      @ hint_opt ~should_check_package_boundary env c_atc_super_constraint
      @ hint_opt ~should_check_package_boundary env c_atc_default
    | TCConcrete { c_tc_type } ->
      hint ~should_check_package_boundary env c_tc_type
  in
  List.concat_map ~f tcs

(* Treat private or internal class members as internal *)
let at_least_internal = function
  | Internal
  | Private
  | ProtectedInternal ->
    true
  | Protected
  | Public ->
    false

let class_vars env cvs =
  let f cv =
    let tenv = Env.set_internal env.tenv (at_least_internal cv.cv_visibility) in
    let env = { env with tenv } in
    type_hint ~is_enforceable:true env cv.cv_type
  in
  List.concat_map ~f cvs

let method_ env m =
  (* `__RequirePackage` on a method grants signature-time access to its
     packages, mirroring what `Typing_class` does for the method body. *)
  let tenv =
    Env.assert_packages_loaded_from_attr env.tenv m.m_user_attributes
  in
  (* Add method type parameters to environment and localize the bounds
     and where constraints *)
  let (tenv, ty_err_opt) =
    Phase.localize_and_add_ast_generic_parameters_and_where_constraints
      tenv
      ~ignore_errors:true
      m.m_tparams
      m.m_where_constraints
  in
  Option.iter ~f:(Typing_error_utils.add_typing_error ~env:tenv) ty_err_opt;
  (* Only throw hack error if class and method are both public *)
  let tenv =
    Env.set_internal
      tenv
      (at_least_internal m.m_visibility || Env.get_internal tenv)
  in

  let env = { env with tenv } in
  check_splat_is_tuple env m.m_params
  @ fun_params env m.m_params
  @ tparams env m.m_tparams
  @ where_constrs env m.m_where_constraints
  @ type_hint ~is_enforceable:true env m.m_ret
  @ callable_type_hint_shape_splat_field_denotability_errors env m.m_ret

let methods env = List.concat_map ~f:(method_ env)

let method_opt env = Option.value_map ~default:[] ~f:(method_ env)

let hint_no_kind_check env (p, h) =
  hint_ ~in_signature:true ~report_redundant_shape_splat:true env p h

let class_ tenv c =
  let env =
    {
      typedef_tparams = [];
      tenv;
      in_interface = Ast_defs.is_c_interface c.c_kind;
    }
  in
  let {
    c_span = _;
    c_annotation = _;
    c_mode = _;
    c_final = _;
    c_is_xhp = _;
    c_has_xhp_keyword = _;
    c_kind;
    c_name;
    c_tparams;
    c_extends;
    c_uses;
    c_xhp_category = _;
    c_reqs;
    c_implements;
    c_consts;
    c_typeconsts;
    c_vars;
    c_methods;
    c_xhp_children = _;
    c_xhp_attrs = _;
    (* Collapsed into c_vars during Naming *)
    c_xhp_attr_uses = _;
    (* These represent `attribute :a;` declarations, and it is a parse error
     * to write `attribute :a<string>` *)
    c_namespace = _;
    c_user_attributes = _;
    c_file_attributes = _;
    c_enum;
    c_doc_comment = _;
    c_emit_id = _;
    c_internal = _;
    c_module = _;
    c_docs_url = _;
    c_package = _;
  } =
    c
  in

  (* Add type parameters to typing environment and localize the bounds *)
  let (tenv, ty_err_opt) =
    let req_class_constraints =
      List.filter_map c_reqs ~f:(fun req ->
          match req with
          | (t, RequireClass) ->
            let pos = fst t in
            Some ((pos, Hthis), Ast_defs.Constraint_eq, t)
          | _ -> None)
    in
    Phase.localize_and_add_ast_generic_parameters_and_where_constraints
      tenv
      ~ignore_errors:true
      c_tparams
      req_class_constraints
  in
  Option.iter ~f:(Typing_error_utils.add_typing_error ~env:tenv) ty_err_opt;
  let env = { env with tenv } in
  let (c_constructor, c_statics, c_methods) = split_methods c_methods in
  let (c_static_vars, c_vars) = split_vars c_vars in
  List.concat
    [
      (if not Ast_defs.(is_c_interface c_kind) then
        method_opt env c_constructor
      else
        []);
      tparams env c_tparams;
      (* Extends clause must be checked, so that we reject public classes extending internal ones *)
      hints ~in_signature:true env c_extends;
      (* But for interfaces and trait use, we allow internal *)
      hints ~in_signature:false env c_implements;
      hints ~in_signature:false env c_uses;
      requirements env c_reqs;
      typeconsts env c_typeconsts c_name;
      class_vars env c_static_vars;
      class_vars env c_vars;
      consts env c_consts;
      methods env c_statics;
      methods env c_methods;
      (* Regular enums enforce the base at runtime; enum classes do not. *)
      enum_opt ~base_is_enforceable:(Ast_defs.is_c_enum c_kind) env c_enum;
    ]

let typedef tenv (t : (_, _) typedef) =
  let {
    t_tparams;
    t_annotation = _;
    t_name;
    t_as_constraint;
    t_super_constraint;
    t_assignment;
    t_runtime_type = _;
    t_mode = _;
    t_namespace = _;
    t_user_attributes = _;
    t_span = _;
    t_emit_id = _;
    t_is_ctx = _;
    t_file_attributes = _;
    t_internal = _;
    t_module = _;
    t_docs_url = _;
    t_doc_comment = _;
    t_package = _;
  } =
    t
  in
  let ( should_check_internal_signature,
        should_check_package_boundary,
        typedef_tparams,
        hint_constraints_pairs ) =
    match t_assignment with
    (* We only need to check that the type alias as a public API if it's transparent, since
       an opaque type alias is inherently internal *)
    (* Since type aliases cannot have constraints we shouldn't check
       if its type params satisfy the constraints of any tapply it
       references. *)
    | SimpleTypeDef { tvh_vis = Transparent; tvh_hint } ->
      let open Typing_error.Primary.Package in
      (true, `Yes Transparent_type_alias, t_tparams, [(tvh_hint, [])])
    | SimpleTypeDef { tvh_vis = _; tvh_hint } ->
      (false, `No, [], [(tvh_hint, [])])
    | CaseType (variant, variants) ->
      let variants = variant :: variants in
      let hint_constraints_pairs =
        List.map variants ~f:(fun v -> (v.tctv_hint, v.tctv_where_constraints))
      in
      let open Typing_error.Primary.Package in
      (false, `Yes Case_type, [], hint_constraints_pairs)
  in
  (* We don't allow constraints on typdef parameters, but we still
     need to record their kinds in the generic var environment *)
  let tenv_with_typedef_tparams =
    let (env, ty_err_opt) =
      let where_constraints = [] in
      Phase.localize_and_add_ast_generic_parameters_and_where_constraints
        tenv
        ~ignore_errors:true
        t_tparams
        where_constraints
    in
    Option.iter ~f:(Typing_error_utils.add_typing_error ~env) ty_err_opt;
    env
  in

  (* For typdefs, we do want to do the simple kind checks on the body
     (e.g., arities match up), but no constraint checks. We need to check the
     kinds of typedefs separately, because check_happly replaces all the generic
     parameters of typedefs by Tany, which makes the kind check moot *)
  maybe
    (* We always check the constraints for internal types, so treat in_signature:true *)
    (Typing_type_integrity.check_hint_integrity
       ~in_signature:true
       ~should_check_package_boundary)
    tenv_with_typedef_tparams
    t_as_constraint;
  maybe
    (Typing_type_integrity.check_hint_integrity
       ~in_signature:true
       ~should_check_package_boundary)
    tenv_with_typedef_tparams
    t_super_constraint;
  (* TODO check kinded-ness for constraints too *)
  List.iter hint_constraints_pairs ~f:(fun (hint, _constraints) ->
      Typing_type_integrity.check_hint_integrity
        ~in_signature:should_check_internal_signature
        ~should_check_package_boundary
        tenv_with_typedef_tparams
        hint);
  let env = { typedef_tparams; tenv; in_interface = false } in
  (* We checked the kinds already above.  *)
  Option.value_map ~default:[] ~f:(hint_no_kind_check env) t.t_as_constraint
  @ Option.value_map
      ~default:[]
      ~f:(hint_no_kind_check env)
      t.t_super_constraint
  @ List.concat_map hint_constraints_pairs ~f:(fun (hint, constraints) ->
        let (tenv, _err) =
          Phase.localize_and_add_where_constraints
            tenv
            ~ignore_errors:true
            (Typing_case_type_utils.filter_where_clauses_with_recursive_mentions
               tenv
               t_name
               constraints)
        in
        let env = { typedef_tparams; tenv; in_interface = false } in
        hint_no_kind_check env hint @ where_constrs env constraints)

let global_constant tenv gconst =
  let env = { typedef_tparams = []; tenv; in_interface = false } in
  let {
    cst_annotation = _;
    cst_mode = _;
    cst_name = _;
    cst_type;
    cst_value = _;
    cst_namespace = _;
    cst_span = _;
    cst_emit_id = _;
    cst_module = _;
    cst_package = _;
  } =
    gconst
  in
  hint_opt ~should_check_package_boundary:`No env cst_type

let hint
    ?(should_check_package_boundary =
      Typing_error.Primary.Package.(`Yes Symbol))
    tenv
    h =
  let env = { typedef_tparams = []; tenv; in_interface = false } in
  hint ~in_signature:false ~should_check_package_boundary env h

(** Check well-formedness of type hints. See .mli file for more. *)
let expr tenv ((), _p, e) =
  (* We don't recurse on expressions here because this is called by Typing.expr *)
  match e with
  | Is (_, h)
  | As { expr = _; hint = h; is_nullable = _; enforce_deep = _ } ->
    hint tenv h ~should_check_package_boundary:`No
  | Cast (h, _) -> hint tenv h
  | New (_, hl, _, _, _)
  | Call { targs = hl; _ } ->
    List.concat_map hl ~f:(fun (_, h) ->
        (* ignore package checks on targs *)
        hint ~should_check_package_boundary:`No tenv h)
  | Lfun (f, _)
  | Efun { ef_fun = f; _ } ->
    fun_ tenv f
  | ExpressionTree _
  | Invalid _
  | Shape _
  | ValCollection _
  | KeyValCollection _
  | Null
  | This
  | True
  | False
  | Omitted
  | Id _
  | Lvar _
  | Dollardollar _
  | Clone _
  | Array_get _
  | Obj_get _
  | Class_get _
  | Class_const _
  | FunctionPointer _
  | Int _
  | Float _
  | String _
  | String2 _
  | PrefixedString _
  | Yield _
  | Await _
  | Delay _
  | ReadonlyExpr _
  | Tuple _
  | List _
  | Unop _
  | Binop _
  | Assign _
  | Pipe _
  | Eif _
  | Xml _
  | Import _
  | Collection _
  | Lplaceholder _
  | Method_caller _
  | Pair _
  | EnumClassLabel _
  | ET_Splice _
  | Hole _
  | Package _
  | Nameof _
  | DestructureShape _
  | DestructureTuple _ ->
    []

(** Check well-formedness of type hints. See .mli file for more. *)
let _toplevel_def tenv = function
  (* This function is not used but ensures we don't forget to
   * extend this module for future top-level definitions we may add. *)
  | Fun f ->
    let {
      fd_namespace = _;
      fd_mode = _;
      fd_file_attributes = _;
      fd_fun;
      fd_name = _;
      fd_internal = _;
      fd_module = _;
      fd_tparams = _;
      fd_where_constraints = _;
      fd_package = _;
    } =
      f
    in

    fun_ tenv fd_fun
  | Constant gc -> global_constant tenv gc
  | Typedef td -> typedef tenv td
  | Class c -> class_ tenv c
  | ClassAlias _
  | Stmt _
  | Namespace _
  | NamespaceUse _
  | SetNamespaceEnv _
  | FileAttributes _
  | SetModule _
  | Module _ ->
    []
