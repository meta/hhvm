(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

(** Resolution of shape field names to the runtime array keys they denote. *)

open Typing_defs

module type Env = sig
  type env

  val get_class :
    env -> Decl_provider.type_key -> Decl_provider.class_decl Decl_entry.t

  val get_const :
    env -> Decl_provider.class_decl -> string -> class_const option
end

module Make (Env : Env) : sig
  include module type of TShapeField.Make (Env)

  (** Whether the resolved member was declared in a bundled HHI enum, including
      when it is referenced through a different receiver. *)
  val is_hhi_enum_member : Env.env -> class_const -> bool

  (** The runtime array key that [field] denotes, or [None] when it is not
      statically known. Values of bundled HHI enum members are not trusted.
      Records dependencies on the classes and constants it reads. *)
  val runtime_value : Env.env -> tshape_field_name -> shape_key_value option
end

val make_with_ctx : Provider_context.t -> tshape_field_name -> TShapeField.t

include module type of Make (struct
  include Typing_env

  type env = Typing_env_types.env
end)
