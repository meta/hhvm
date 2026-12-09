(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

open Hh_prelude
open Typing_defs

let runtime_class_name = Hhbc_string_utils.mangle_class_name

module type Env = sig
  type env

  val get_class :
    env -> Decl_provider.type_key -> Decl_provider.class_decl Decl_entry.t

  val get_const :
    env -> Decl_provider.class_decl -> string -> class_const option
end

module Make (Env : Env) = struct
  include TShapeField.Make (Env)

  let is_hhi_enum_member env const =
    Pos_or_decl.is_hhi const.cc_pos
    &&
    match Env.get_class env const.cc_origin with
    | Decl_entry.Found origin ->
      let kind = Folded_class.kind origin in
      Ast_defs.is_c_enum kind || Ast_defs.is_c_enum_class kind
    | Decl_entry.DoesNotExist
    | Decl_entry.NotYetAvailable ->
      false

  let runtime_value env (field : tshape_field_name) : shape_key_value option =
    match field with
    | TSFregex_group (_, literal) ->
      Option.map (Hhbc_string_utils.parse_int_literal literal) ~f:(fun n ->
          SKVInt n)
    | TSFlit_str (_, value) -> Some (SKVString value)
    | TSFclass_const ((_, class_name), (_, "class")) ->
      let (_ : Decl_provider.class_decl Decl_entry.t) =
        Env.get_class env class_name
      in
      Some (SKVString (runtime_class_name class_name))
    | TSFclass_const ((_, class_name), (_, member_name)) ->
      (match Env.get_class env class_name with
      | Decl_entry.Found cls -> Env.get_const env cls member_name
      | Decl_entry.DoesNotExist
      | Decl_entry.NotYetAvailable ->
        None)
      |> Option.bind ~f:(fun const ->
             match const.cc_abstract with
             | CCAbstract _ -> None
             | CCConcrete when is_hhi_enum_member env const -> None
             | CCConcrete ->
               Const_value.concrete_value ~member_name const.cc_value)
end

include Make (struct
  include Typing_env

  type env = Typing_env_types.env
end)

let make_with_ctx ctx =
  let env = Typing_env_types.empty ctx Relative_path.default ~droot:None in
  make env
