(*
 * Copyright (c) 2015, Facebook, Inc.
 * All rights reserved.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

(** Watch out!
  * - Errors consist of both the things we call errors (severity = Err) and the things we call warnings (errors with severity = Warning)
  * - We never do 'try' logic with warnings (if we do, it's a bug). See `try_with_result` logic
  * - For fixmes/ignore: The things we call warnings (errors with severity = Warning) can sometimes have error (non-warning) codes: see `try_apply_fixme `
*)

open Hh_prelude

type error_code = int

(** see .mli **)
type format =
  | Context
  | Raw
  | Highlighted
  | Plain
  | Extended
  | PlainHighlighted
  | Agent

let claim_as_reason : Pos.t Message.t -> Pos_or_decl.t Message.t =
 (fun (p, m) -> (Pos_or_decl.of_raw_pos p, m))

(* The file of analysis being currently performed *)
let current_file : Relative_path.t ref = ref Relative_path.default

let current_span : Pos.t ref = ref Pos.none

let ignore_pos_outside_current_span : bool ref = ref false

let allow_errors_in_default_path = ref true

type finalized_diagnostic = (Pos.absolute, Pos.absolute) User_diagnostic.t
[@@deriving eq, ord, show]

type diagnostic = (Pos.t, (Pos_or_decl.t[@hash.ignore])) User_diagnostic.t
[@@deriving eq, hash, ord, show]

type per_file_diagnostics = diagnostic list

type t = diagnostic list Relative_path.Map.t [@@deriving eq, show]

type severity = User_diagnostic.severity

let has_severity_err (e : diagnostic) : bool =
  match e.User_diagnostic.severity with
  | User_diagnostic.Err -> true
  | User_diagnostic.Warning _ -> false

let files_t_fold v ~f ~init =
  Relative_path.Map.fold v ~init ~f:(fun path v acc -> f path v acc)

let files_t_map v ~f = Relative_path.Map.map v ~f

(** [files_t_merge f x y] is a merge by [file], i.e. given "x:t" and "y:t" it
goes through every (file) mentioned in either of them, and combines
the diagnostics-lists using the provided callback. Cost is O(x). *)
let files_t_merge
    ~(f :
       Relative_path.t ->
       diagnostic list option ->
       diagnostic list option ->
       diagnostic list option)
    (x : t)
    (y : t) : t =
  (* Using fold instead of merge to make the runtime proportional to the size
   * of first argument (like List.rev_append ) *)
  Relative_path.Map.fold x ~init:y ~f:(fun path x acc ->
      let y = Relative_path.Map.find_opt y path in
      match f path (Some x) y with
      | None -> Relative_path.Map.remove acc path
      | Some data -> Relative_path.Map.add acc ~key:path ~data)

let files_t_to_list x =
  files_t_fold x ~f:(fun _ x acc -> List.rev_append x acc) ~init:[] |> List.rev

(** Values constructed here should not be used with incremental mode.
See assert in incremental_update. *)
let from_diagnostic_list diagnostics =
  if List.is_empty diagnostics then
    Relative_path.Map.empty
  else
    Relative_path.Map.singleton Relative_path.default diagnostics

(* Get most recently-ish added error. *)
let get_last diagnostics_map =
  (* If this map has more than one element, we pick an arbitrary file. Because
   * of that, we might not end up with the most recent error and generate a
   * less-specific error message. This should be rare. *)
  match Relative_path.Map.max_binding_opt diagnostics_map with
  | None -> None
  | Some (_, diagnostics_list) ->
    (match List.rev diagnostics_list with
    | [] -> None
    | e :: _ -> Some e)

module Error = struct
  type t = diagnostic [@@deriving ord]

  let hash_for_saved_state (error : t) : Warnings_saved_state.ErrorHash.t =
    User_diagnostic.hash_diagnostic_for_saved_state error
end

module ErrorSet = Stdlib.Set.Make (Error)

module FinalizedError = struct
  type t = finalized_diagnostic [@@deriving ord]
end

module FinalizedErrorSet = Stdlib.Set.Make (FinalizedError)

let (get_hh_fixme_pos : (Pos.t -> error_code -> Pos.t option) ref) =
  ref (fun _ _ -> None)

let (get_disallowed_fixme_pos : (Pos.t -> error_code -> Pos.t option) ref) =
  ref (fun _ _ -> None)

let (get_ignore_pos : (Pos.t -> error_code -> Pos.t option) ref) =
  ref (fun _ _ -> None)

let drop_fixmed_errors (diagnostics : ('a, 'b) User_diagnostic.t list) :
    ('a, 'b) User_diagnostic.t list =
  List.filter diagnostics ~f:(fun e -> not e.User_diagnostic.is_fixmed)

let drop_fixmed_errors_in_files (t : t) : t =
  Relative_path.Map.fold
    t
    ~init:Relative_path.Map.empty
    ~f:(fun file diagnostics acc ->
      let diagnostics_without_fixmes = drop_fixmed_errors diagnostics in
      if List.is_empty diagnostics_without_fixmes then
        acc
      else
        Relative_path.Map.add acc ~key:file ~data:diagnostics_without_fixmes)

let drop_fixmes_if (diagnostics : t) (drop : bool) : t =
  if drop then
    drop_fixmed_errors_in_files diagnostics
  else
    diagnostics

(** Get all diagnostics emitted. Drops diagnostics with valid HH_FIXME comments
    unless ~drop_fixmed:false is set. *)
let get_diagnostic_list ?(drop_fixmed = true) diagnostics =
  files_t_to_list (drop_fixmes_if diagnostics drop_fixmed)

let (diagnostics_map : diagnostic list Relative_path.Map.t ref) =
  ref Relative_path.Map.empty

let accumulate_errors = ref false

(* Are we in the middle of folding a decl? ("lazy" means it happens on-demand
   during the course of the typecheck, rather than all upfront). *)
let in_lazy_decl = ref false

let badpos_message =
  Printf.sprintf
    "Incomplete position information! Your type error is in this file, but we could only find related positions in another file. %s"
    Error_message_sentinel.please_file_a_bug_message

let badpos_message_2 =
  Printf.sprintf
    "Incomplete position information! We couldn't find the exact line of your type error in this definition. %s"
    Error_message_sentinel.please_file_a_bug_message

let try_with_result (f1 : unit -> 'res) (f2 : 'res -> diagnostic -> 'res) : 'res
    =
  let diagnostics_map_copy = !diagnostics_map in
  let accumulate_errors_copy = !accumulate_errors in
  let get_hh_fixme_pos_copy = !get_hh_fixme_pos in
  (get_hh_fixme_pos := (fun _ _ -> None));
  diagnostics_map := Relative_path.Map.empty;
  accumulate_errors := true;
  let (result, diagnostics) =
    Utils.try_finally
      ~f:
        begin
          fun () ->
            let result = f1 () in
            (result, !diagnostics_map)
        end
      ~finally:
        begin
          fun () ->
            diagnostics_map := diagnostics_map_copy;
            accumulate_errors := accumulate_errors_copy;
            get_hh_fixme_pos := get_hh_fixme_pos_copy
        end
  in
  match get_last diagnostics with
  | None -> result
  | Some
      User_diagnostic.
        {
          severity;
          code;
          claim;
          reasons;
          explanation;
          quickfixes;
          custom_msgs;
          function_pos;
          is_fixmed = _;
        } ->
    (* Remove bad position sentinel if present: we might be about to add a new primary
     * error position. *)
    let (claim, reasons) =
      let (prim_pos, msg) = claim in
      if String.equal msg badpos_message || String.equal msg badpos_message_2
      then
        match reasons with
        | [] -> failwith "in try_with_result"
        | (_p, claim) :: reasons -> ((prim_pos, claim), reasons)
      else
        (claim, reasons)
    in
    let error =
      User_diagnostic.make
        severity
        code
        claim
        reasons
        explanation
        ~quickfixes
        ~custom_msgs
        ?function_pos
    in
    (* We ensure warnings do not affect typechecker behavior and are not lost *)
    (match severity with
    | User_diagnostic.Err -> f2 result error
    | User_diagnostic.Warning _ ->
      if !accumulate_errors then begin
        let current_list =
          Relative_path.Map.find_opt !diagnostics_map !current_file
          |> Option.value ~default:[]
        in
        diagnostics_map :=
          Relative_path.Map.add
            !diagnostics_map
            ~key:!current_file
            ~data:(error :: current_list)
      end;
      result)

(* Reset diagnostics before running [f] so that we can return the diagnostics
 * caused by f. These diagnostics are not added in the global list of diagnostics. *)
let do_ ?(drop_fixmed = true) f =
  let diagnostics_map_copy = !diagnostics_map in
  let accumulate_errors_copy = !accumulate_errors in
  diagnostics_map := Relative_path.Map.empty;
  accumulate_errors := true;
  let get_hh_fixme_pos_copy = !get_hh_fixme_pos in
  let (result, out_diagnostics) =
    Utils.try_finally
      ~f:
        begin
          fun () ->
            let result = f () in
            (result, !diagnostics_map)
        end
      ~finally:
        begin
          fun () ->
            diagnostics_map := diagnostics_map_copy;
            accumulate_errors := accumulate_errors_copy;
            get_hh_fixme_pos := get_hh_fixme_pos_copy
        end
  in
  let out_diagnostics = files_t_map ~f:List.rev out_diagnostics in
  (drop_fixmes_if out_diagnostics drop_fixmed, result)

let run_in_context path f =
  let context_copy = !current_file in
  current_file := path;
  Utils.try_finally ~f ~finally:(fun () -> current_file := context_copy)

let run_with_span span f =
  let old_span = !current_span in
  current_span := span;
  Utils.try_finally ~f ~finally:(fun () -> current_span := old_span)

(* Log important data if lazy_decl triggers a crash *)
let lazy_decl_error_logging error diagnostics_map to_absolute to_string =
  let diagnostics_list = files_t_to_list !diagnostics_map in
  (* Print the current diagnostics list, which should be empty *)
  Printf.eprintf "%s" "Error list(should be empty):\n";
  List.iter diagnostics_list ~f:(fun err ->
      let msg = err |> to_absolute |> to_string in
      Printf.eprintf "%s\n" msg);
  Printf.eprintf "%s" "Offending error:\n";
  Printf.eprintf "%s" error;

  (* Print out a larger stack trace *)
  Printf.eprintf "%s" "Callstack:\n";
  Printf.eprintf
    "%s"
    (Stdlib.Printexc.raw_backtrace_to_string
       (Stdlib.Printexc.get_callstack 500));

  (* Exit with special error code so we can see the log after *)
  Exit.exit Exit_status.Lazy_decl_bug

(*****************************************************************************)
(* Error code printing. *)
(*****************************************************************************)
let compare_internal
    (x : ('a, 'b) User_diagnostic.t) (y : ('a, 'b) User_diagnostic.t) : int =
  let User_diagnostic.
        {
          severity = x_severity;
          code = x_code;
          claim = x_claim;
          reasons = x_messages;
          explanation = _;
          custom_msgs = _;
          quickfixes = _;
          is_fixmed = _;
          function_pos = _;
        } =
    x
  in
  let User_diagnostic.
        {
          severity = y_severity;
          code = y_code;
          claim = y_claim;
          reasons = y_messages;
          explanation = _;
          custom_msgs = _;
          quickfixes = _;
          is_fixmed = _;
          function_pos = _;
        } =
    y
  in
  (* /!\ KEEP THIS IN SYNC WITH errors_impl.rs, `fn cmp_impl` *)
  let comparison = 0 in
  (* order by severity *)
  let comparison =
    if comparison = 0 then
      User_diagnostic.compare_severity x_severity y_severity
    else
      comparison
  in
  (* order by file *)
  let comparison =
    if comparison = 0 then
      Relative_path.compare
        (fst x_claim |> Pos.filename)
        (fst y_claim |> Pos.filename)
    else
      comparison
  in
  (* Then within each file, sort by phase *)
  let comparison =
    let x_phase = x_code / 1000 in
    let y_phase = y_code / 1000 in
    if comparison = 0 then
      Int.compare x_phase y_phase
    else
      comparison
  in
  (* If the phases are the same, sort by position *)
  let comparison =
    if comparison = 0 then
      Pos.compare (fst x_claim) (fst y_claim)
    else
      comparison
  in
  (* If the primary positions are also the same, sort by message text *)
  let comparison =
    if comparison = 0 then
      String.compare (snd x_claim) (snd y_claim)
    else
      comparison
  in
  (* If the message text is also the same, then continue comparing
     the reason messages (which indicate the reason why Hack believes
     there is an error reported in the claim message) *)
  let comparison =
    if comparison = 0 then
      (List.compare (Message.compare Pos_or_decl.compare)) x_messages y_messages
    else
      comparison
  in
  (* If everything else is the same, compare by code *)
  let comparison =
    if comparison = 0 then
      Int.compare x_code y_code
    else
      comparison
  in
  comparison

let sort (diagnostics : diagnostic list) : diagnostic list =
  List.sort ~compare:compare_internal diagnostics
  |> List.remove_consecutive_duplicates
       ~equal:(fun x y ->
         (* If two diagnostics have the exact same messages and positions but different codes,
            consider them equal for deduplication *)
         compare_internal
           {
             x with
             User_diagnostic.code = x.User_diagnostic.code / 1000 * 1000;
           }
           {
             y with
             User_diagnostic.code = y.User_diagnostic.code / 1000 * 1000;
           }
         |> Int.equal 0)
       ~which_to_keep:`First (* Match Rust dedup_by *)

let get_sorted_diagnostic_list ?(drop_fixmed = true) diagnostics =
  sort (files_t_to_list (drop_fixmes_if diagnostics drop_fixmed))

let sort_and_finalize (diagnostics : t) : finalized_diagnostic list =
  diagnostics
  |> get_sorted_diagnostic_list
  |> List.map ~f:User_diagnostic.to_absolute

(* Getters and setter for passed-in map, based on current context *)
let get_current_list t =
  Relative_path.Map.find_opt t !current_file |> Option.value ~default:[]

let set_current_list file_t_map new_list =
  file_t_map :=
    Relative_path.Map.add !file_t_map ~key:!current_file ~data:new_list

let run_and_check_for_errors (f : unit -> 'res) : 'res * bool =
  let old_diagnostics_list = get_current_list !diagnostics_map in
  let count_errors lst = List.count lst ~f:has_severity_err in
  let old_count = count_errors old_diagnostics_list in
  let result = f () in
  let new_diagnostics_list = get_current_list !diagnostics_map in
  let new_count = count_errors new_diagnostics_list in
  (result, not (Int.equal old_count new_count))

let do_with_context ?(drop_fixmed = true) path f =
  run_in_context path (fun () -> do_ ~drop_fixmed f)

(** Turn on lazy decl mode for the duration of the closure.
    This runs without returning the original state,
    since we collect it later in do_with_lazy_decls_ *)
let run_in_decl_mode f =
  let old_in_lazy_decl = !in_lazy_decl in
  in_lazy_decl := true;
  Utils.try_finally ~f ~finally:(fun () -> in_lazy_decl := old_in_lazy_decl)

let read_lines path =
  try In_channel.read_lines path with
  | Sys_error _ ->
    (try Multifile.read_file_from_multifile path with
    | Sys_error _ -> [])

let read_lines_for_highlighted path =
  let lines = read_lines path in
  if List.for_all lines ~f:Stdlib.String.is_valid_utf_8 then
    Some lines
  else
    None

let num_digits x = int_of_float (Float.log10 (float_of_int x)) + 1

(* Sort [xs] such that all the values that return the same
   value for (f x) are consecutive. For any two elements
   x1 and x2 in xs where (f x1) = (f x2), if x1 occurs before x2 in
   xs, then x1 also occurs before x2 in the returned list. *)
let combining_sort (xs : 'a list) ~(f : 'a -> string) : _ list =
  let rec build_map xs grouped keys =
    match xs with
    | x :: xs ->
      let key = f x in
      (match Map.find grouped key with
      | Some members ->
        let grouped = Map.set grouped ~key ~data:(members @ [x]) in
        build_map xs grouped keys
      | None ->
        let grouped = Map.set grouped ~key ~data:[x] in
        build_map xs grouped (key :: keys))
    | [] -> (grouped, keys)
  in
  let (grouped, keys) = build_map xs String.Map.empty [] in
  List.concat_map (List.rev keys) ~f:(fun fn -> Map.find_exn grouped fn)

let format_or_default = function
  | Some error_format -> error_format
  | None -> Highlighted

(* E.g. "10 errors, 11 warnings found." *)
let format_summary
    format
    ~(error_count : int)
    ~(warning_count : int)
    ~(dropped_count : int option)
    ~(max_errors : int option) : string option =
  let no_errors_string = "No errors!" in
  match format with
  | Context
  | Agent
  | Highlighted
  | PlainHighlighted ->
    let error_count_message =
      if Int.( = ) error_count 0 then
        no_errors_string
      else
        Printf.sprintf
          "%d error%s"
          error_count
          (if error_count = 1 then
            ""
          else
            "s")
    in
    let warning_count_message =
      if Int.( = ) warning_count 0 then
        ""
      else
        Printf.sprintf
          "%s %d warning%s"
          (if Int.( = ) error_count 0 then
            ""
          else
            ",")
          warning_count
          (if warning_count = 1 then
            ""
          else
            "s")
    in
    let found_s =
      if Int.( > ) (error_count + warning_count) 0 then
        " found"
      else
        ""
    in
    let truncated_message =
      match (max_errors, dropped_count) with
      | (Some max_errors, Some dropped_count) when dropped_count > 0 ->
        Printf.sprintf
          " (only showing first %d, dropped %d)"
          max_errors
          dropped_count
      | (Some max_errors, None) when error_count + warning_count >= max_errors
        ->
        Printf.sprintf " (max-errors is %d; more errors may exist)" max_errors
      | _ -> ""
    in
    Some
      (error_count_message
      ^ warning_count_message
      ^ found_s
      ^ truncated_message
      ^ "\n")
  | Extended
  | Raw
  | Plain ->
    if Int.equal 0 (error_count + warning_count) then
      Some (no_errors_string ^ "\n")
    else
      None

let to_string error = User_diagnostic.to_string error

let log_unexpected error path desc =
  Hack_event_logger.invariant_violation_bug
    desc
    ~path
    ~pos:
      (error
      |> User_diagnostic.to_absolute
      |> User_diagnostic.get_pos
      |> Pos.show_absolute);
  Hh_logger.log
    "UNEXPECTED: %s\n%s"
    desc
    (Exception.get_current_callstack_string 99 |> Exception.clean_stack);
  ()

let add_error_impl error =
  if !accumulate_errors then
    let () =
      match !current_file with
      | path
        when Relative_path.equal path Relative_path.default
             && not !allow_errors_in_default_path ->
        log_unexpected error path "adding an error in default path"
      | _ -> ()
    in
    (* Cheap test to avoid duplicating most recent error *)
    let diagnostics_list = get_current_list !diagnostics_map in
    match diagnostics_list with
    | old_error :: _ when equal_diagnostic error old_error -> ()
    | _ -> set_current_list diagnostics_map (error :: diagnostics_list)
  else
    (* We have an error, but haven't handled it in any way *)
    let msg = error |> User_diagnostic.to_absolute |> to_string in
    if !in_lazy_decl then
      lazy_decl_error_logging
        msg
        diagnostics_map
        User_diagnostic.to_absolute
        to_string
    else if error.User_diagnostic.is_fixmed then
      ()
    else
      Utils.assert_false_log_backtrace (Some msg)

(* Whether we've found at least one error (not warning) *)
let currently_has_errors () =
  List.exists (get_current_list !diagnostics_map) ~f:has_severity_err

module Parsing = Error_codes.Parsing
module Naming = Error_codes.Naming
module NastCheck = Error_codes.NastCheck
module Typing = Error_codes.Typing
module GlobalAccessCheck = Error_codes.GlobalAccessCheck

(*****************************************************************************)
(* Types *)
(*****************************************************************************)

module type Error_category = Error_category.S

(*****************************************************************************)
(* HH_FIXMEs hook *)
(*****************************************************************************)

(* The 'phps FixmeAllHackErrors' tool must be kept in sync with this list *)
let hard_banned_codes =
  I_set.of_list
    [
      Typing.err_code Typing.InvalidIsAsExpressionHint;
      Typing.err_code Typing.InvalidEnforceableTypeArgument;
      Typing.err_code Typing.RequireArgsReify;
      Typing.err_code Typing.InvalidReifiedArgument;
      Typing.err_code Typing.GenericsNotAllowed;
      Typing.err_code Typing.InvalidNewableTypeArgument;
      Typing.err_code Typing.InvalidNewableTypeParamConstraints;
      Typing.err_code Typing.NewWithoutNewable;
      Typing.err_code Typing.NewClassReified;
      Typing.err_code Typing.MemoizeReified;
      Typing.err_code Typing.ClassGetReified;
    ]

let allowed_fixme_codes_strict = ref I_set.empty

let set_allow_errors_in_default_path x = allow_errors_in_default_path := x

let is_allowed_code_strict (code : error_code) =
  I_set.mem code !allowed_fixme_codes_strict

let code_agnostic_fixme = ref false

(*****************************************************************************)
(* Diagnostics accumulator. *)
(*****************************************************************************)

(* We still want to error somewhere to avoid silencing any kind of errors, which
 * could cause errors to creep into the codebase. *)
let wrap_error_in_different_file ~current_file ~current_span claim reasons =
  let reasons = claim :: reasons in
  let message =
    List.map reasons ~f:(fun (pos, msg) ->
        Pos.print_verbose_relative (Pos_or_decl.unsafe_to_raw_pos pos)
        ^ ": "
        ^ msg)
  in
  let stack =
    Exception.get_current_callstack_string 99 |> Exception.clean_stack
  in
  Hack_event_logger.type_check_primary_position_bug
    ~current_file
    ~message
    ~stack;
  let claim =
    if Pos.equal current_span Pos.none then
      (Pos.make_from current_file, badpos_message)
    else
      (current_span, badpos_message_2)
  in
  (claim, reasons)

(* If primary position in error list isn't in current file, wrap with a sentinel error *)
let check_pos_msg :
    Pos.t Message.t * Pos_or_decl.t Message.t list ->
    Pos.t Message.t * Pos_or_decl.t Message.t list =
 fun (claim, reasons) ->
  let pos = fst claim in
  let current_file = !current_file in
  let current_span = !current_span in
  (* If error is reported inside the current span, or no span has been set but the error
   * is reported in the current file, then accept the error *)
  if
    !ignore_pos_outside_current_span
    || Pos.contains current_span pos
    || Pos.equal current_span Pos.none
       && Relative_path.equal (Pos.filename pos) current_file
    || Relative_path.equal current_file Relative_path.default
  then
    (claim, reasons)
  else
    wrap_error_in_different_file
      ~current_file
      ~current_span
      (claim_as_reason claim)
      reasons

let add_error_with_fixme_error error explanation ~fixme_pos =
  let User_diagnostic.
        {
          severity;
          code;
          claim = _;
          reasons = _;
          explanation = _;
          quickfixes;
          custom_msgs;
          function_pos;
          is_fixmed = _;
        } =
    error
  in
  add_error_impl error;
  add_error_impl
  @@ User_diagnostic.make
       severity
       code
       (fixme_pos, explanation)
       []
       Explanation.empty
       ~quickfixes
       ~custom_msgs
       ?function_pos

let add_applied_fixme error =
  let error = { error with User_diagnostic.is_fixmed = true } in
  add_error_impl error

type suppression_kind =
  | Fixme of { forbidden_decl_fixme: bool }
  | Ignore

let get_fixme (pos : Pos.t) code : (Pos.t * suppression_kind) option =
  match !get_hh_fixme_pos pos code with
  | Some pos -> Some (pos, Fixme { forbidden_decl_fixme = false })
  | None ->
    (match !get_ignore_pos pos code with
    | Some pos -> Some (pos, Ignore)
    | None ->
      (match !get_disallowed_fixme_pos pos code with
      | Some pos -> Some (pos, Fixme { forbidden_decl_fixme = true })
      | None -> None))

type fixme_error = {
  explanation: string;
  fixme_pos: Pos.t;
}

type fixme_outcome =
  | Not_fixmed of fixme_error option
  | Fixmed

let try_apply_fixme pos code severity : fixme_outcome =
  match get_fixme pos code with
  | None ->
    (* Fixmes and banned decl fixmes are separated by the parser because Errors can't recover
     * the position information after the fact. This is the default case, where an HH_FIXME
     * comment is not present. Therefore, the remaining cases are variations on behavior when
     * a fixme is present *)
    Not_fixmed None
  | Some (fixme_pos, fixme_kind) ->
    let severity_based_on_code =
      (* We use severity based on code for warning-to-error migration scenarios.
         Sometimes we want to introduce an new error as a warning first. In that case,
         to avoid having to codemod any HH_IGNORE along with their codes when the
         warnings become errors, we'll first make the errors have a non-warning code
         but have warning severity at first, and we'll force suppression using HH_FIXME instead of HH_IGNORE. *)
      match Error_codes.Warning.of_enum code with
      | Some _ -> User_diagnostic.Warning { is_trusted = true }
      | None -> User_diagnostic.Err
    in
    (match (severity_based_on_code, fixme_kind) with
    | (User_diagnostic.Err, Fixme { forbidden_decl_fixme }) ->
      if I_set.mem code hard_banned_codes then
        let explanation =
          Printf.sprintf
            "You cannot use `HH_FIXME` or `HH_IGNORE_ERROR` comments to suppress error %d, and this cannot be enabled by configuration"
            code
        in
        Not_fixmed (Some { explanation; fixme_pos })
      else if Relative_path.(is_hhi (prefix (Pos.filename pos))) then
        Fixmed
      else if forbidden_decl_fixme then
        let explanation =
          Printf.sprintf
            "You cannot use `HH_FIXME` or `HH_IGNORE_ERROR` comments to suppress error %d in declarations"
            code
        in
        Not_fixmed (Some { explanation; fixme_pos })
      else if is_allowed_code_strict code then
        Fixmed
      else
        let explanation =
          Printf.sprintf
            "You cannot use `HH_FIXME` or `HH_IGNORE_ERROR` comments to suppress error %d"
            code
        in
        Not_fixmed (Some { explanation; fixme_pos })
    | (User_diagnostic.Warning _, Fixme _) ->
      let explanation =
        Printf.sprintf
          "You cannot use `HH_FIXME` comments to suppress warnings. Use `HH_IGNORE[%d]` instead."
          code
      in
      Not_fixmed (Some { explanation; fixme_pos })
    | (User_diagnostic.Warning _, Ignore) -> Fixmed
    | (User_diagnostic.Err, Ignore) ->
      let explanation =
        match severity with
        | User_diagnostic.Err ->
          Printf.sprintf
            "You cannot use `HH_IGNORE` to suppress non-warning code %d. Hack errors should not be suppressed. You should try your best to fix the code causing the error, or incidents will happen."
            code
        | User_diagnostic.Warning _ ->
          Printf.sprintf
            "This warning code %d will soon be migrated to be an error. Try your best to fix it, or if not possible, suppress it with `HH_FIXME` instead of `HH_IGNORE` and report your case to us."
            code
      in
      Not_fixmed (Some { explanation; fixme_pos }))

let is_suppressed error =
  let User_diagnostic.{ severity; code; claim = (pos, _); _ } = error in
  match try_apply_fixme pos code severity with
  | Fixmed -> true
  | Not_fixmed _ -> false

let add_diagnostic (diag : diagnostic) =
  let User_diagnostic.
        {
          severity;
          code;
          claim;
          reasons;
          explanation;
          quickfixes;
          custom_msgs;
          function_pos;
          is_fixmed = _;
        } =
    diag
  in
  let (claim, reasons) = check_pos_msg (claim, reasons) in
  let diag =
    User_diagnostic.make
      severity
      code
      claim
      reasons
      explanation
      ~quickfixes
      ~custom_msgs
      ?function_pos
  in

  let pos = fst claim in

  match try_apply_fixme pos code severity with
  | Not_fixmed None -> add_error_impl diag
  | Not_fixmed (Some { explanation; fixme_pos }) ->
    add_error_with_fixme_error diag explanation ~fixme_pos
  | Fixmed -> add_applied_fixme diag

let merge diagnostics' diagnostics =
  let append _ x y =
    let x = Option.value x ~default:[] in
    let y = Option.value y ~default:[] in
    Some (List.rev_append x y)
  in
  files_t_merge ~f:append diagnostics' diagnostics

let incremental_update ~(old : t) ~(new_ : t) ~(rechecked : Relative_path.Set.t)
    : t =
  (* Helper to detect coding oversight *)
  let assert_path_is_real (path : Relative_path.t) : unit =
    if Relative_path.equal path Relative_path.default then
      Utils.assert_false_log_backtrace
        (Some
           ("Default (untracked) error sources should not get into incremental "
           ^ "mode. There might be a missing call to `Diagnostics.do_with_context`/"
           ^ "`run_in_context` somwhere or incorrectly used `Diagnostics.from_diagnostic_list`."
           ))
  in

  (* Replace old diagnostics with new *)
  let res : t =
    files_t_merge new_ old ~f:(fun path new_ old ->
        assert_path_is_real path;
        match new_ with
        | Some new_ -> Some new_
        | None -> old)
  in
  (* For files that were rechecked, but had no diagnostics - remove them from maps *)
  let res : t =
    Relative_path.Set.fold rechecked ~init:res ~f:(fun path acc ->
        if Relative_path.Map.mem new_ path then
          acc
        else
          Relative_path.Map.remove acc path)
  in
  res

let add_list severity code ?quickfixes (claim : _ Message.t) reasons explanation
    =
  add_diagnostic
  @@ User_diagnostic.make severity code claim reasons explanation ?quickfixes

let add severity code pos msg =
  add_list severity code (pos, msg) [] Explanation.empty

let count ?(drop_fixmed = true) diagnostics =
  files_t_fold
    (drop_fixmes_if diagnostics drop_fixmed)
    ~f:(fun _ x acc -> acc + List.length x)
    ~init:0

let has_no_errors_or_warnings ?(drop_fixmed = true) diagnostics =
  Relative_path.Map.is_empty (drop_fixmes_if diagnostics drop_fixmed)

let has_errors ?(drop_fixmed = true) diagnostics =
  let diagnostics = drop_fixmes_if diagnostics drop_fixmed in
  Relative_path.Map.exists diagnostics ~f:(fun _path diagnostics ->
      List.exists diagnostics ~f:has_severity_err)

let has_no_errors ?(drop_fixmed = true) diagnostics =
  not (has_errors ~drop_fixmed diagnostics)

let get_current_span () = !current_span

and empty = Relative_path.Map.empty

let from_file_diagnostic_list
    (diagnostics : (Relative_path.t * diagnostic) list) : t =
  List.fold
    diagnostics
    ~init:Relative_path.Map.empty
    ~f:(fun diagnostics (file, diag) ->
      let diagnostics_for_file =
        Relative_path.Map.find_opt diagnostics file |> Option.value ~default:[]
      in
      let diagnostics_for_file = diag :: diagnostics_for_file in
      Relative_path.Map.add diagnostics ~key:file ~data:diagnostics_for_file)

let as_map (t : t) : diagnostic list Relative_path.Map.t = t

let merge_into_current diagnostics =
  diagnostics_map := merge diagnostics !diagnostics_map

(*****************************************************************************)
(* Accessors. (All methods delegated to the parameterized module.) *)
(*****************************************************************************)

let per_file_diagnostic_count
    ?(drop_fixmed = true) (diagnostics : per_file_diagnostics) : int =
  let diagnostics =
    if drop_fixmed then
      drop_fixmed_errors diagnostics
    else
      diagnostics
  in
  List.length diagnostics

let per_file_warning_count
    ?(drop_fixmed = true) (diagnostics : per_file_diagnostics) : int =
  let diagnostics =
    if drop_fixmed then
      drop_fixmed_errors diagnostics
    else
      diagnostics
  in
  List.fold diagnostics ~init:0 ~f:(fun acc (diag : diagnostic) ->
      acc
      +
      match diag.User_diagnostic.severity with
      | User_diagnostic.Warning _ -> 1
      | User_diagnostic.Err -> 0)

let get_file_diagnostics ?(drop_fixmed = true) (t : t) (file : Relative_path.t)
    : per_file_diagnostics =
  match Relative_path.Map.find_opt t file with
  | None -> []
  | Some diagnostics ->
    if drop_fixmed then
      drop_fixmed_errors diagnostics
    else
      diagnostics

let fold_per_file_diagnostics (diagnostics : per_file_diagnostics) ~init ~f =
  List.fold diagnostics ~init ~f

let iter_diagnostic_list ?(drop_fixmed = true) f diagnostics =
  List.iter ~f (get_sorted_diagnostic_list ~drop_fixmed diagnostics)

let fold_errors
    ?(drop_fixmed = true)
    (t : t)
    ~(init : 'a)
    ~(f : Relative_path.t -> diagnostic -> 'a -> 'a) =
  let t = drop_fixmes_if t drop_fixmed in
  files_t_fold t ~init ~f:(fun source diagnostics acc ->
      List.fold_right diagnostics ~init:acc ~f:(f source))

(** Get paths that have diagnostics which haven't been HH_FIXME'd. *)
let get_failed_files (diagnostics : t) =
  let diagnostics = drop_fixmed_errors_in_files diagnostics in
  files_t_fold diagnostics ~init:Relative_path.Set.empty ~f:(fun source _ acc ->
      Relative_path.Set.add acc source)

(** Count diagnostics which haven't been HH_FIXME'd. *)
let error_count : t -> int =
 fun diagnostics ->
  Relative_path.Map.fold diagnostics ~init:0 ~f:(fun _path diagnostics count ->
      count + per_file_diagnostic_count ~drop_fixmed:true diagnostics)

let warning_count : t -> int =
 fun diagnostics ->
  Relative_path.Map.fold diagnostics ~init:0 ~f:(fun _path diagnostics count ->
      count + per_file_warning_count ~drop_fixmed:true diagnostics)

let warning_counts_by_code : t -> int I_map.t =
 fun diagnostics ->
  let diagnostics = drop_fixmed_errors_in_files diagnostics in
  Relative_path.Map.fold
    diagnostics
    ~init:I_map.empty
    ~f:(fun _path diagnostics acc ->
      List.fold diagnostics ~init:acc ~f:(fun acc (diag : diagnostic) ->
          match diag.User_diagnostic.severity with
          | User_diagnostic.Warning _ ->
            let code = diag.User_diagnostic.code in
            let count = I_map.find_opt code acc |> Option.value ~default:0 in
            I_map.add code (count + 1) acc
          | User_diagnostic.Err -> acc))

exception Done of I_set.t

(** This ignores warnings. *)
let first_n_distinct_error_codes ~(n : int) (t : t) : error_code list =
  let codes =
    try
      Relative_path.Map.fold
        t
        ~init:I_set.empty
        ~f:(fun _path diagnostics codes ->
          List.fold
            diagnostics
            ~init:codes
            ~f:(fun codes User_diagnostic.{ severity; code; _ } ->
              match severity with
              | User_diagnostic.Err ->
                let codes = I_set.add code codes in
                if I_set.cardinal codes >= n then
                  raise (Done codes)
                else
                  codes
              | User_diagnostic.Warning _ -> codes))
    with
    | Done codes -> codes
  in
  I_set.elements codes

(** Get the error code of the first error which hasn't been HH_FIXME'd. *)
let choose_code_opt (t : t) : int option =
  drop_fixmed_errors_in_files t |> first_n_distinct_error_codes ~n:1 |> List.hd

let as_telemetry_summary : t -> Telemetry.t =
 fun diagnostics ->
  Telemetry.create ()
  |> Telemetry.int_ ~key:"count" ~value:(error_count diagnostics)
  |> Telemetry.int_ ~key:"warning_count" ~value:(warning_count diagnostics)
  |> Telemetry.int_list
       ~key:"first_5_distinct_error_codes"
       ~value:
         (first_n_distinct_error_codes
            ~n:5
            (drop_fixmed_errors_in_files diagnostics))

let as_telemetry
    ~limit
    ~with_context_limit
    ~(error_to_string : finalized_diagnostic -> string)
    (diagnostics : t) : Telemetry.t =
  let module L = struct
    type error_to_process = {
      error: diagnostic;
      include_context: bool;
    }
  end in
  let diagnostics = drop_fixmed_errors_in_files diagnostics in
  let total_count = error_count diagnostics in
  let ( (diagnostics : L.error_to_process list Relative_path.Map.t),
        _,
        is_truncated ) =
    Relative_path.Map.fold
      diagnostics
      ~init:(Relative_path.Map.empty, 0, false)
      ~f:(fun
           path
           file_diagnostics
           ((diagnostics_acc, diagnostics_acc_count, is_truncated) as acc)
         ->
        if is_truncated then
          acc
        else
          let file_diagnostics_count = List.length file_diagnostics in
          let remaining_capacity = limit - diagnostics_acc_count in
          let is_truncated = remaining_capacity < file_diagnostics_count in
          let file_diagnostics =
            if is_truncated then
              List.take file_diagnostics remaining_capacity
            else
              file_diagnostics
          in
          let file_diagnostics =
            let remaining_with_context =
              with_context_limit - diagnostics_acc_count
            in
            List.mapi file_diagnostics ~f:(fun i error ->
                L.{ error; include_context = i < remaining_with_context })
          in
          ( Relative_path.Map.add
              diagnostics_acc
              ~key:path
              ~data:file_diagnostics,
            diagnostics_acc_count + file_diagnostics_count,
            is_truncated ))
  in
  let error_to_telemetry ({ L.error; include_context } : L.error_to_process) :
      Telemetry.t =
    let rel_err = User_diagnostic.to_relative error in
    let { User_diagnostic.severity; code; _ } = rel_err in
    let telemetry =
      Telemetry.create ()
      |> Telemetry.string_
           ~key:"error_severity"
           ~value:(User_diagnostic.Severity.to_all_caps_string severity)
      |> Telemetry.int_ ~key:"error_code" ~value:code
      |> Telemetry.string_
           ~key:"line_agnostic_hash"
           ~value:(Printf.sprintf "%x" (Error.hash_for_saved_state error))
      |> Telemetry.json
           ~key:"error_json"
           ~value:
             (User_diagnostic.to_json
                ~human_formatter:None
                ~filename_to_string:Relative_path.suffix
                rel_err)
    in
    if include_context then
      telemetry
      |> Telemetry.string_
           ~key:"error_context"
           ~value:(error_to_string @@ User_diagnostic.to_absolute error)
    else
      telemetry
  in
  let by_file =
    Relative_path.Map.fold
      diagnostics
      ~init:(Telemetry.create ())
      ~f:(fun path diagnostics t ->
        Telemetry.object_list
          t
          ~key:(Relative_path.suffix path)
          ~value:(List.map diagnostics ~f:error_to_telemetry))
  in
  Telemetry.create ()
  |> Telemetry.int_ ~key:"total_count" ~value:total_count
  |> Telemetry.bool_ ~key:"is_truncated" ~value:is_truncated
  |> Telemetry.object_ ~key:"by_file" ~value:by_file

(*****************************************************************************)
(* Error code printing. *)
(*****************************************************************************)

let experimental_feature pos msg =
  add User_diagnostic.Err 0 pos ("Cannot use experimental feature: " ^ msg)

(*****************************************************************************)
(* Typing errors *)
(*****************************************************************************)
let log_exception_occurred pos e =
  let pos_str = pos |> Pos.to_absolute |> Pos.string in
  Hack_event_logger.type_check_exn_bug ~path:(Pos.filename pos) ~pos:pos_str ~e;
  Hh_logger.error
    "Exception while typechecking at position %s\n%s"
    pos_str
    (Exception.to_string e)

let log_invariant_violation ~desc pos telemetry =
  let pos_str = pos |> Pos.to_absolute |> Pos.string in
  Hack_event_logger.invariant_violation_bug
    desc
    ~path:(Pos.filename pos)
    ~pos:pos_str
    ~telemetry;
  Hh_logger.error
    "Invariant violation at position %s\n%s"
    pos_str
    Telemetry.(telemetry |> string_ ~key:"desc" ~value:desc |> to_string)

(* The contents of the following error message can trigger `hh rage` in
 * sandcastle. If you change it, please make sure the existing trigger in
 * `flib/intern/sandcastle/hack/SandcastleCheckHackOnDiffsStep.php` still
 * catches this error message. *)
let please_file_a_bug_message =
  let hacklang_feedback_support_link =
    "https://fb.workplace.com/groups/hackforhiphop/"
  in
  let hh_rage = Markdown_lite.md_codify "hh rage" in
  Printf.sprintf
    "Please run %s and post in %s."
    hh_rage
    hacklang_feedback_support_link

let remediation_message =
  Printf.sprintf
    "Addressing other errors, restarting the typechecker with %s, or rebasing might resolve this error."
    (Markdown_lite.md_codify "hh restart")

let internal_compiler_error_msg =
  Printf.sprintf
    "Encountered an internal compiler error while typechecking this. %s %s"
    remediation_message
    please_file_a_bug_message

let invariant_violation pos telemetry desc ~report_to_user =
  log_invariant_violation ~desc pos telemetry;
  if report_to_user then
    add_diagnostic
    @@ User_diagnostic.make_err
         Error_codes.Typing.(to_enum InvariantViolated)
         (pos, internal_compiler_error_msg)
         []
         Explanation.empty

let exception_occurred pos exn =
  log_exception_occurred pos exn;
  add_diagnostic
  @@ User_diagnostic.make_err
       Error_codes.Typing.(to_enum ExceptionOccurred)
       (pos, internal_compiler_error_msg)
       []
       Explanation.empty

let internal_error pos msg =
  add_diagnostic
  @@ User_diagnostic.make_err
       Error_codes.Typing.(to_enum InternalError)
       (pos, "Internal error: " ^ msg)
       []
       Explanation.empty

let typechecker_timeout pos fn_name seconds =
  let claim =
    ( pos,
      Printf.sprintf
        "Type checker timed out after %d seconds whilst checking function %s"
        seconds
        fn_name )
  in
  add_diagnostic
  @@ User_diagnostic.make_err
       Error_codes.Typing.(to_enum TypecheckerTimeout)
       claim
       []
       Explanation.empty

(*****************************************************************************)
(* Typing decl errors *)
(*****************************************************************************)

(** TODO: Remove use of `User_diagnostic.t` representation for nested error  *)
let function_is_not_dynamically_callable function_name error =
  let function_name = Markdown_lite.md_codify (Render.strip_ns function_name) in
  let nested_error_reason = User_diagnostic.to_list_ error in
  add_list
    User_diagnostic.Err
    (User_diagnostic.get_code error)
    ( User_diagnostic.get_pos error,
      "Function  " ^ function_name ^ " is not dynamically callable." )
    nested_error_reason
    Explanation.empty

(** TODO: Remove use of `User_diagnostic.t` representation for nested error  *)
let method_is_not_dynamically_callable
    pos
    method_name
    class_name
    support_dynamic_type_attribute
    parent_class_opt
    error_opt =
  let method_name = Markdown_lite.md_codify (Render.strip_ns method_name) in
  let class_name = Markdown_lite.md_codify (Render.strip_ns class_name) in

  let (code, pos, nested_error_reason) =
    match error_opt with
    | None -> (Typing.err_code Typing.ImplementsDynamic, pos, [])
    | Some error ->
      ( User_diagnostic.get_code error,
        User_diagnostic.get_pos error,
        User_diagnostic.to_list_ error )
  in

  let parent_class_reason =
    match parent_class_opt with
    | None -> []
    | Some (parent_class_pos, parent_class_name) ->
      let parent_class_name =
        Markdown_lite.md_codify (Render.strip_ns parent_class_name)
      in
      [
        ( parent_class_pos,
          "Method "
          ^ method_name
          ^ " is defined in the super class "
          ^ parent_class_name
          ^ " and is not overridden" );
      ]
  in

  let attribute_reason =
    match support_dynamic_type_attribute with
    | true -> []
    | false ->
      [
        ( Pos_or_decl.of_raw_pos pos,
          "A parameter of "
          ^ method_name
          ^ " is not enforceable. "
          ^ "Try adding the <<"
          ^ Naming_special_names.UserAttributes.uaSupportDynamicType
          ^ ">> attribute to "
          ^ "the method to check if its code is safe for dynamic calling." );
      ]
  in

  add_list
    User_diagnostic.Err
    code
    ( pos,
      "Method  "
      ^ method_name
      ^ " in class "
      ^ class_name
      ^ " is not dynamically callable." )
    (parent_class_reason @ attribute_reason @ nested_error_reason)
    Explanation.empty

(* Raise different types of error for accessing global variables. *)
let global_access_error error_code pos message =
  add User_diagnostic.Err (GlobalAccessCheck.err_code error_code) pos message

(*****************************************************************************)
(* Printing *)
(*****************************************************************************)

let convert_errors_to_string
    ?(include_filename = false) (diagnostics : diagnostic list) : string list =
  List.fold_right
    ~init:[]
    ~f:(fun err acc_out ->
      let User_diagnostic.
            {
              severity = _;
              code = _;
              claim;
              reasons;
              custom_msgs;
              explanation = _;
              quickfixes = _;
              is_fixmed = _;
              function_pos = _;
            } =
        err
      in
      let acc_out = custom_msgs @ acc_out in
      List.fold_right
        ~init:acc_out
        ~f:(fun (pos, msg) acc_in ->
          let pos = Pos_or_decl.unsafe_to_raw_pos pos in
          let result = Format.asprintf "%a %s" Pos.pp pos msg in
          if include_filename then
            let full_result =
              Printf.sprintf
                "%s %s"
                (Pos.to_absolute pos |> Pos.filename)
                result
            in
            full_result :: acc_in
          else
            result :: acc_in)
        (claim_as_reason claim :: reasons))
    diagnostics

(*****************************************************************************)
(* Try if errors. *)
(*****************************************************************************)

let try_ f1 f2 = try_with_result f1 (fun _ err -> f2 err)

let try_no_errors (f : unit -> 'a) : bool =
  try_
    (fun () ->
      let _ = f () in
      true)
    (fun _ -> false)

(*****************************************************************************)
(* Do. *)
(*****************************************************************************)

let ignore_ f =
  let allow_errors_in_default_path_copy = !allow_errors_in_default_path in
  let ignore_pos_outside_current_span_copy = !ignore_pos_outside_current_span in
  set_allow_errors_in_default_path true;
  ignore_pos_outside_current_span := true;
  let (_, result) = do_ f in
  set_allow_errors_in_default_path allow_errors_in_default_path_copy;
  ignore_pos_outside_current_span := ignore_pos_outside_current_span_copy;
  result

let try_when f ~if_error_and:condition ~then_:do_ =
  try_with_result f (fun result error ->
      (* Note: we only reach here for errors proper (severity = Err) *)
      if condition () then
        do_ error
      else
        add_diagnostic error;
      result)

let filter (diagnostics : t) ~(f : Relative_path.t -> diagnostic -> bool) : t =
  Relative_path.Map.filter_map diagnostics ~f:(fun path diagnostics ->
      let diagnostics = List.filter diagnostics ~f:(f path) in
      Option.some_if (not (List.is_empty diagnostics)) diagnostics)

let fold (diagnostics : t) ~(init : 'acc) ~f =
  Relative_path.Map.fold diagnostics ~init ~f:(fun path diagnostics acc ->
      List.fold diagnostics ~init:acc ~f:(fun acc error -> f path error acc))

let count_errors_and_warnings (diagnostics_list : (_, _) User_diagnostic.t list)
    : int * int =
  List.fold
    diagnostics_list
    ~init:(0, 0)
    ~f:(fun (err_count, warn_count) { User_diagnostic.severity; _ } ->
      match severity with
      | User_diagnostic.Warning _ -> (err_count, warn_count + 1)
      | User_diagnostic.Err -> (err_count + 1, warn_count))

let filter_out_mergebase_warnings
    (mergebase_warning_hashes : Warnings_saved_state.t option) (diagnostics : t)
    : t =
  match mergebase_warning_hashes with
  | None -> diagnostics
  | Some mergebase_warning_hashes ->
    filter diagnostics ~f:(fun _path error ->
        match error.User_diagnostic.severity with
        | User_diagnostic.Err -> true
        | User_diagnostic.Warning _ ->
          not
            (Warnings_saved_state.mem
               (Error.hash_for_saved_state error)
               mergebase_warning_hashes))

let filter_out_warnings (diagnostics : t) : t =
  filter diagnostics ~f:(fun _path error ->
      match error.User_diagnostic.severity with
      | User_diagnostic.Err -> true
      | User_diagnostic.Warning _ -> false)

let make_warning_saved_state (diagnostics : t) : Warnings_saved_state.t =
  fold diagnostics ~init:Warnings_saved_state.empty ~f:(fun _path error ss ->
      match error.User_diagnostic.severity with
      | User_diagnostic.Err -> ss
      | User_diagnostic.Warning _ ->
        let hash = Error.hash_for_saved_state error in
        Warnings_saved_state.add hash ss)

module WarningKey = struct
  type t = int * Pos.t [@@deriving ord]
end

module WarningKeySet = Stdlib.Set.Make (WarningKey)

let collect_warning_keys (f : unit -> unit) : (int * Pos.t) list =
  let (diagnostics, ()) = do_ ~drop_fixmed:false f in
  Relative_path.Map.fold diagnostics ~init:[] ~f:(fun _path diagnostics acc ->
      List.fold diagnostics ~init:acc ~f:(fun acc diag ->
          match diag.User_diagnostic.severity with
          | User_diagnostic.Warning _ ->
            (diag.User_diagnostic.code, fst diag.User_diagnostic.claim) :: acc
          | User_diagnostic.Err -> acc))

let mark_warnings_trusted (keys : (int * Pos.t) list) : unit =
  let key_set =
    List.fold keys ~init:WarningKeySet.empty ~f:(fun acc key ->
        WarningKeySet.add key acc)
  in
  diagnostics_map :=
    Relative_path.Map.map !diagnostics_map ~f:(fun diagnostics ->
        List.map diagnostics ~f:(fun diag ->
            match diag.User_diagnostic.severity with
            | User_diagnostic.Warning { is_trusted = false }
              when WarningKeySet.mem
                     (diag.User_diagnostic.code, fst diag.User_diagnostic.claim)
                     key_set ->
              {
                diag with
                User_diagnostic.severity =
                  User_diagnostic.Warning { is_trusted = true };
              }
            | _ -> diag))

let mark_all_warnings_trusted () : unit =
  diagnostics_map :=
    Relative_path.Map.map !diagnostics_map ~f:(fun diagnostics ->
        List.map diagnostics ~f:(fun diag ->
            match diag.User_diagnostic.severity with
            | User_diagnostic.Warning { is_trusted = false } ->
              {
                diag with
                User_diagnostic.severity =
                  User_diagnostic.Warning { is_trusted = true };
              }
            | _ -> diag))
