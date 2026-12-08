(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

type t

(** Layout matches Rust [DeclWithHash]: the declaration is field zero. *)
type 'a decl_with_hash = {
  decl: 'a;
  hash: File_info.Decl_hash_short.t;
}

(** Initialize with a given [Rust_provider_backend.t] value (constructed on the
    Rust side) instead of the default backend constructed by [make]. *)
val set : t -> unit

val push_local_changes : t -> unit

val pop_local_changes : t -> unit

type find_symbol_fn = string -> (File_info.pos * File_info.name_type) option

type ctx_proxy = {
  get_entry_contents: Relative_path.t -> string option;
  is_pos_in_ctx: File_info.pos -> bool;
  find_fun_canon_name_in_context: string -> string option;
  find_type_canon_name_in_context: string -> string option;
  find_const_in_context: find_symbol_fn;
  find_fun_in_context: find_symbol_fn;
  find_type_in_context: find_symbol_fn;
  find_module_in_context: find_symbol_fn;
}

module Decl : sig
  val direct_decl_parse_and_cache :
    t -> Relative_path.t -> string -> Direct_decl_parser.parsed_file_with_hashes

  (** Directly add decls to the underlying store without processing them (no
      removing php_stdlib decls, deduping, or removing naming conflict losers) *)
  val add_shallow_decls : t -> (string * Shallow_decl_defs.decl) list -> unit

  val get_fun :
    t -> ctx_proxy option -> string -> Shallow_decl_defs.fun_decl option

  val get_shallow_class :
    t -> ctx_proxy option -> string -> Shallow_decl_defs.class_decl option

  val get_typedef :
    t -> ctx_proxy option -> string -> Shallow_decl_defs.typedef_decl option

  val get_gconst :
    t -> ctx_proxy option -> string -> Shallow_decl_defs.const_decl option

  val get_module :
    t -> ctx_proxy option -> string -> Shallow_decl_defs.module_decl option

  val get_folded_class :
    t -> ctx_proxy option -> string -> Decl_defs.decl_class_type option

  val declare_folded_class : t -> ctx_proxy option -> string -> unit

  (** Old declarations with the upper 62 bits of their position-sensitive naming-table hashes. *)
  val get_old_defs :
    t ->
    File_info.names ->
    Shallow_decl_defs.class_decl decl_with_hash option S_map.t
    * Shallow_decl_defs.fun_decl decl_with_hash option S_map.t
    * Shallow_decl_defs.typedef_decl decl_with_hash option S_map.t
    * Shallow_decl_defs.const_decl decl_with_hash option S_map.t
    * Shallow_decl_defs.module_decl decl_with_hash option S_map.t

  val oldify_defs : t -> File_info.names -> unit

  val remove_defs : t -> File_info.names -> unit

  val remove_folded_classes : t -> File_info.names -> unit

  val remove_old_defs : t -> File_info.names -> unit
end

module File : sig
  val get_contents : t -> Relative_path.t -> string option

  val provide_file_for_tests : t -> Relative_path.t -> string -> unit

  val remove_batch : t -> Relative_path.Set.t -> unit
end

module Naming : sig
  module type ReverseNamingTable = sig
    type pos

    val add : t -> string -> pos -> unit

    val get_pos : t -> ctx_proxy option -> string -> pos option

    val remove_batch : t -> string list -> unit
  end

  module Types : sig
    include
      ReverseNamingTable
        with type pos = File_info.pos * Naming_types.kind_of_type

    val get_canon_name : t -> ctx_proxy option -> string -> string option
  end

  module Funs : sig
    include ReverseNamingTable with type pos = File_info.pos

    val get_canon_name : t -> ctx_proxy option -> string -> string option
  end

  module Consts : sig
    include ReverseNamingTable with type pos = File_info.pos
  end

  module Modules : sig
    include ReverseNamingTable with type pos = File_info.pos
  end

  val get_db_path : t -> Naming_sqlite.db_path option

  val set_db_path : t -> Naming_sqlite.db_path -> unit

  (** This function searches all three namespaces (types, funs, consts) to
      find which one contains each Dep.t. The earlier functions in this module
      only search one specified namespace. Note: this function doesn't
      use the sharedmem cache of names - doesn't benefit from it, doesn't
      write into it. *)
  val get_filenames_by_hash : t -> Typing_deps.DepSet.t -> Relative_path.Set.t
end
