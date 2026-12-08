(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

open Hh_prelude
open OUnit2
open Typing_defs
module Env = Typing_env
module Reason = Typing_reason
module TySet = Typing_set

let path = Relative_path.from_root ~suffix:"recursive_typeconst.php"

let class_name = "\\RecursiveBuilder"

let typeconst_name = "TNext"

let repo =
  [
    ( path,
      {|<?hh
interface RecursiveBuilder {
  abstract const type TNext as RecursiveBuilder with {
    type TNext = this::TNext;
  };
}

interface BuilderHolder {
  abstract const type TBuilder as RecursiveBuilder;
}
|}
    );
  ]

let project ?(typeconst = typeconst_name) env root =
  let ((env, error, cycles), ty) =
    Typing_taccess.expand_with_env
      { empty_expand_env with this_ty = root }
      env
      root
      (Pos_or_decl.none, typeconst)
      ~allow_abstract_tconst:true
  in
  assert_equal None error;
  assert_equal [] cycles;
  (env, ty)

let receiver expression_ids =
  let class_ty =
    mk (Reason.none, Tclass ((Pos_or_decl.none, class_name), nonexact, []))
  in
  mk
    ( Reason.none,
      Tdependent (DTexpr (Expression_id.make expression_ids), class_ty) )

let generic_name ty =
  match get_node ty with
  | Tgeneric name -> name
  | _ -> assert_failure "expected an abstract type-constant projection"

let assert_equivalent env expected actual =
  assert_equal
    ~msg:"a fixed-point projection must preserve its receiver's generic"
    ~printer:Fn.id
    (generic_name expected)
    (generic_name actual);
  assert_bool
    "projecting again must preserve the receiver's type"
    (Typing_subtype.is_sub_type env expected actual
    && Typing_subtype.is_sub_type env actual expected)

let test_recursive_projections _ =
  Typing_subtype.set_fun_refs ();
  Common_provider.run_test repo ~f:(fun provider ->
      let ctx = Common_provider.make_empty_ctx provider in
      let env = Typing_env_types.empty ctx path ~droot:None in
      let pos = Pos.make path (Lexing.from_string "") in
      let (env, _) = Env.set_inference_env_pos env (Some pos) in
      let expression_ids = Expression_id.make_provider () in
      let class_projection_name = class_name ^ "::" ^ typeconst_name in
      let (env, left) = project env (receiver expression_ids) in
      let bounds = Env.get_upper_bounds env class_projection_name in
      let (env, right) = project env (receiver expression_ids) in
      let env =
        List.fold (List.init 20 ~f:Fn.id) ~init:env ~f:(fun env _ ->
            fst (project env (receiver expression_ids)))
      in
      let holder =
        mk
          ( Reason.none,
            Tclass ((Pos_or_decl.none, "\\BuilderHolder"), nonexact, []) )
      in
      let (env, builder) = project ~typeconst:"TBuilder" env holder in
      let (env, held) = project env builder in
      assert_bool
        "receiver projections must remain distinct"
        (not (String.equal (generic_name left) (generic_name right)));
      assert_bool
        "separate receiver projections must not be interchangeable"
        ((not (Typing_subtype.is_sub_type env left right))
        && not (Typing_subtype.is_sub_type env right left));
      assert_bool
        "another receiver must not grow the shared class bounds"
        (TySet.equal bounds (Env.get_upper_bounds env class_projection_name));
      assert_bool
        "a type-constant receiver must retain its own projection"
        ((not (Typing_subtype.is_sub_type env held left))
        && not (Typing_subtype.is_sub_type env left held));
      let (env, held_next) = project env held in
      assert_equivalent env held held_next;
      let (env, left_next) = project env left in
      assert_equivalent env left left_next;
      let (env, right_next) = project env right in
      assert_equivalent env right right_next)

let () =
  Event_logger.init_fake ();
  run_test_tt_main
    ("recursive type-constant projections"
    >::: ["fixed point and separate receivers" >:: test_recursive_projections])
