(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

(* Module for providing "agent help" guidance. Agents are supposed to call hh
   --agent-help before using hh. If they don't, [inject_if_needed] can print its
   contents to stderr.

   To this end, we use marker files in the [agent_sessions] directory under
   [Tmp.hh_server_tmp_dir]. Both files are always empty, we only check for their
   existence:
   - [<session_id>.requested] indicates that an agent explicitly called --agent-help
   - [<session_id>.injected] records if we already injected agent help before. *)

(** Used on direct --agent-help calls: Print agent help to stdout, update
    markers, and log to Scuba. The caller must initialize telemetry before
    calling. *)
val show_explicit_help : unit -> unit

(** Prints contents of hh --agent-help to stderr, if the following conditions
    hold:
    - An agent session id is set
    - According to the marker files, the agent has not called hh --agent-help
    - According to the marker files, we have not previously injected agent help
      when this agent used hh.

    Updates the marker files and logs to Scuba. The caller must initialize
    telemetry before calling. *)
val inject_if_needed : unit -> unit
