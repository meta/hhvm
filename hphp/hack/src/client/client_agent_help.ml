(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

open Hh_prelude

(** Raw guidance shared by explicit stdout help and wrapped stderr injections. *)
let content : string =
  {agent_help|# Type-checking
1. **Start with `hh --single`** for localized error signals (paths relative to
   `www/`); iterate until it passes:
   `cd "$(sl root)/www" && hh --single path/to/file.php`. For several files, repeat
   the flag (`hh --single a.php --single b.php`) or use `hh --multi <listfile>`
   (one path per line); extra bare paths are read as the www root, not as files.
2. **Never stop there** — once edits are final, run full `hh` (no file args) to
   catch cross-file breakage: `cd "$(sl root)/www" && hh`
3. **Pass `--reason` with a concise explanation** for any non-trivial `hh`
   command. It is unnecessary for plain `hh`, `hh --single`, and `hh --multi`.

# Locating a symbol's definition

Facts-based autoloading means file paths need not match symbol names, so don't
guess or glob for `<SymbolName>.php`; ask the typechecker:

```bash
cd "$(sl root)/www" && hh --identify <SymbolName> --json --reason '<why>'
```

It prints each declaration's file, line, and kind; `--json` is mandatory. Qualify
methods as `'<Class>::<method>'`; bare method names return `[]`. For unknown names,
search `www` for `class <Name>`, `interface <Name>`, or `function <method>`.
|agent_help}

let injected_content : string =
  Printf.sprintf
    {|
No hh --agent-help call was observed for this session, inlining below:
<content of hh --agent-help>
%s</content of hh --agent-help>
|}
    content

(** Suppress ordinary failures in ancillary agent-help work so they do not abort
    the client's operation. Preserve [Exit_with], which is raised on  Ctrl-C. *)
let run_best_effort (f : unit -> unit) : unit =
  try f () with
  | Exit_status.Exit_with _ as interrupt -> raise interrupt
  | exn ->
    (try
       Hh_logger.log
         "Agent help operation failed: %s"
         (Exception.to_string (Exception.wrap exn))
     with
    | _ -> ())

(** Common path prefix for the session's marker files, with the ID sanitized for filenames. *)
let session_file_prefix (session_id : string) : string =
  let buffer = Buffer.create (String.length session_id) in
  let encode_char (ch : char) : unit =
    match ch with
    | 'a' .. 'z'
    | 'A' .. 'Z'
    | '0' .. '9'
    | '.'
    | '-'
    | '_' ->
      Buffer.add_char buffer ch
    | _ -> Buffer.add_string buffer (Printf.sprintf "%%%02X" (Char.to_int ch))
  in
  String.iter session_id ~f:encode_char;
  Filename.concat
    (Filename.concat Tmp.hh_server_tmp_dir "agent_sessions")
    (Buffer.contents buffer)

(** Path of the marker file recording an explicit [--agent-help] request. *)
let requested_marker_path (session_id : string) : string =
  session_file_prefix session_id ^ ".requested"

(** Path of the marker file recording automatic agent-help injection. *)
let injected_marker_path (session_id : string) : string =
  session_file_prefix session_id ^ ".injected"

(** Check existence while refreshing mtime to extend the marker's lifetime
    under automated tmp cleaning. Missing markers are left absent. *)
let touch_existing_marker (path : string) : bool =
  try
    Sys_utils.touch (Sys_utils.Touch_existing { follow_symlinks = true }) path;
    true
  with
  | Unix.Unix_error (Unix.ENOENT, _, _) -> false

let create_marker (path : string) : unit =
  Sys_utils.mkdir_p (Filename.dirname path);
  Sys_utils.touch
    (Sys_utils.Touch_existing_file_or_create_new
       { mkdir_if_new = false; perm_if_new = 0o600 })
    path

let show_explicit_help () : unit =
  let print_and_record () : unit =
    Printf.printf "%s%!" content;
    match Agent_session_id.get () with
    | None -> ()
    | Some session_id ->
      let requested_path = requested_marker_path session_id in
      let injected_path = injected_marker_path session_id in
      let requested = touch_existing_marker requested_path in
      let (_ : bool) = touch_existing_marker injected_path in
      if not requested then create_marker requested_path
  in
  run_best_effort print_and_record;
  let log () : unit = Hack_event_logger.agent_help ~injected:false in
  run_best_effort log

let inject_if_needed () : unit =
  match Agent_session_id.get () with
  | None -> ()
  | Some session_id ->
    let inject () : unit =
      let requested_path = requested_marker_path session_id in
      let injected_path = injected_marker_path session_id in
      let requested = touch_existing_marker requested_path in
      let injected = touch_existing_marker injected_path in
      if not (requested || injected) then begin
        (* Emit any buffered parser/help output before the stderr guidance. *)
        (try Out_channel.flush stdout with
        | Sys_error _ -> ());
        Printf.fprintf stderr "%s%!" injected_content;
        let record () : unit = create_marker injected_path in
        run_best_effort record;
        Hack_event_logger.agent_help ~injected:true
      end
    in
    run_best_effort inject
