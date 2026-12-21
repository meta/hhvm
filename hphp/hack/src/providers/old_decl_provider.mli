(*
 * Copyright (c) Facebook, Inc. and its affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

open Shallow_decl_defs

(** Number of incremental lookups in the current [Measure] scope where a cached
    old decl had a known hash mismatch and was structurally equal to the current
    decl, including positions. Completed worker measurements are merged here. *)
val mismatched_old_decl_equal_to_current_count : unit -> int

(** Subset of the above for which a recovered remote baseline triggered fanout. *)
val mismatched_old_decl_confirmed_fanout_count : unit -> int

val record_confirmed_fanout : unit -> unit

(** The set identifies classes whose rejected cache entry equalled the
    current decl and for which remote fallback supplied an old decl. *)
val get_old_classes_batch :
  Provider_context.t ->
  during_init:bool ->
  old_names:File_info.Old_names.t ->
  S_set.t ->
  shallow_class option S_map.t * S_set.t

(** Remote fallback, when enabled, requires the expected old hash to match
    the saved-state hash. The final list identifies the same subset as the
    class batch, using dependency hashes to distinguish declaration kinds. *)
val get_old_non_classes_batch :
  Provider_context.t ->
  during_init:bool ->
  old_names:File_info.Old_names.t ->
  funs:S_set.t ->
  types:S_set.t ->
  consts:S_set.t ->
  modules:S_set.t ->
  fun_decl option S_map.t
  * typedef_decl option S_map.t
  * const_decl option S_map.t
  * module_decl option S_map.t
  * Typing_deps.Dep.t list

val oldify_classes_batch : Provider_context.t -> S_set.t -> unit

val remove_old_classes_batch : Provider_context.t -> S_set.t -> unit
