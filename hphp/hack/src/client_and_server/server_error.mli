(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

(** [passed] is true if and only if the check found no type errors.
    [diagnostics] contains the errors and warnings selected for display. *)
val print_diagnostics :
  passed:bool ->
  Out_channel.t ->
  stale_msg:string option ->
  output_json:bool ->
  diagnostic_format:Diagnostics.format option ->
  diagnostics:Diagnostics.finalized_diagnostic list ->
  recheck_stats:Telemetry.t option ->
  unit
