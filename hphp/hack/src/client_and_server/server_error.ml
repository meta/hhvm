(*
 * Copyright (c) 2015, Facebook, Inc.
 * All rights reserved.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

(*****************************************************************************)
(* Error module                                                              *)
(*****************************************************************************)
open Hh_prelude

let get_diagnostics_json
    ~passed
    (diagnostic_format : Diagnostics.format option)
    (diagnostics : Diagnostics.finalized_diagnostic list)
    ~(recheck_stats : Telemetry.t option) =
  let diagnostic_format = Diagnostics.format_or_default diagnostic_format in
  (* for extended reasons, we produce a human-readable format. *)
  let human_formatter =
    Diagnostics.(
      match diagnostic_format with
      | Extended -> Some Extended_diagnostic_formatter.to_string
      | Context
      | Agent
      | Raw
      | Highlighted
      | Plain
      | PlainHighlighted ->
        None)
  in
  let diagnostics_json =
    List.map
      diagnostics
      ~f:(User_diagnostic.to_json ~human_formatter ~filename_to_string:Fn.id)
  in
  let properties =
    [
      ("passed", `Bool passed);
      ("errors", `List diagnostics_json);
      ("version", Hh_version.version_json);
    ]
  in
  let properties =
    match recheck_stats with
    | None -> properties
    | Some telemetry ->
      ("last_recheck", Telemetry.to_yojson telemetry) :: properties
  in
  `Assoc properties

let print_diagnostics_json
    ~passed
    (oc : Out_channel.t)
    (diagnostic_format : Diagnostics.format option)
    (diagnostics : Diagnostics.finalized_diagnostic list)
    (recheck_stats : Telemetry.t option) =
  let res =
    get_diagnostics_json ~passed diagnostic_format diagnostics ~recheck_stats
  in
  Yojson.Safe.to_channel oc res;
  Out_channel.flush oc

let print_diagnostics
    ~passed
    (oc : Out_channel.t)
    ~(stale_msg : string option)
    ~(output_json : bool)
    ~(diagnostic_format : Diagnostics.format option)
    ~(diagnostics : Diagnostics.finalized_diagnostic list)
    ~(recheck_stats : Telemetry.t option) =
  (if output_json then
    print_diagnostics_json
      ~passed
      oc
      diagnostic_format
      diagnostics
      recheck_stats
  else if List.is_empty diagnostics then
    Out_channel.output_string oc "No errors!\n"
  else
    let severity_rank { User_diagnostic.severity; _ } =
      match severity with
      | User_diagnostic.Warning _ -> 0
      | User_diagnostic.Err -> 1
    in
    let compare (rank1, s1) (rank2, s2) =
      match Int.compare rank1 rank2 with
      | 0 -> String.compare s1 s2
      | c -> c
    in
    List.map diagnostics ~f:(fun d ->
        (severity_rank d, Diagnostics.to_string d))
    |> List.dedup_and_sort ~compare
    |> List.iter ~f:(fun (_, s) ->
           Out_channel.output_string oc s;
           Out_channel.output_string oc "\n"));
  Option.iter stale_msg ~f:(fun msg -> Out_channel.output_string oc msg);
  Out_channel.flush oc;
  ()
