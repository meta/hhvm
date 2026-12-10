(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

(** Selects up to [max_diagnostics], giving errors priority over warnings.
    The selected diagnostics retain their input order; printers determine
    display order. The counts include all diagnostics. *)
val take_max_diagnostics :
  ?max_diagnostics:int ->
  Diagnostics.finalized_diagnostic list ->
  Server_command_types.Server_status.diagnostics

(** Might raise {!Naming_table.File_info_not_found} *)
val handle :
  'res.
  Server_env.genv ->
  Server_env.env ->
  is_stale:bool ->
  Server_command_types.cmd_metadata ->
  'res Server_command_types.t ->
  Server_env.env * 'res
