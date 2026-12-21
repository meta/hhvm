(**
 * Copyright (c) 2019, Facebook, Inc.
 * All rights reserved.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

type changed_class = {
  name: string;
  diff: Class_diff.t;
  would_suppress: bool;
      (** For telemetry only. Trusting the stale cached decl would suppress
          fanout for this class change. The cached decl matched the current
          decl, but the recovered remote decl revealed a change. *)
  dep: Typing_deps.Dep.t;
  descendant_deps: Typing_deps.DepSet.t;
}

val fanout_of_changes : ctx:Provider_context.t -> changed_class list -> Fanout.t

(** Counterpart to [fanout_of_changes] calculating fanout if we did not validate
    old decls. Only used for telemetry. Concretely, recomputes fanout excluding
    changes marked [would_suppress], without repeating per-class or aggregate
    logging. Return [Same_as_actual] if no changes are marked. *)
val fanout_with_stale_decls :
  ctx:Provider_context.t -> changed_class list -> Fanout.with_stale_decls

val class_names_from_deps :
  ctx:Provider_context.t ->
  get_classes_in_file:(Relative_path.t -> S_set.t) ->
  Typing_deps.DepSet.t ->
  S_set.t
