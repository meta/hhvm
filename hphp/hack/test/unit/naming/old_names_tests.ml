(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *)

open Hh_prelude

module Hash_asserter = Asserter.Make_asserter (struct
  type t = File_info.Decl_hash.t

  let to_string = File_info.Decl_hash.show

  let is_equal = File_info.Decl_hash.equal
end)

type test_env = {
  ctx: Provider_context.t;
  backend: Rust_provider_backend.t;
  baseline: Naming_table.t;
  file_infos: File_info.t Relative_path.Map.t;
}

let parse (path : Relative_path.t) (contents : string) :
    Direct_decl_parser.parsed_file_with_hashes =
  Direct_decl_parser.parse_and_hash_decls
    (Decl_parser_options.from_parser_options Parser_options.default)
    false
    path
    contents

let file_info (path : Relative_path.t) (contents : string) : File_info.t =
  Direct_decl_parser.decls_to_fileinfo path (parse path contents)

(** Each test has a fresh Rust backend and real SQLite naming baseline. Fixture
    parsing supplies hashes without populating declaration stores. *)
let with_env (files : (string * string) list) (f : test_env -> unit) : bool =
  let run dir =
    Relative_path.set_path_prefix Relative_path.Root dir;
    Relative_path.set_path_prefix Relative_path.Hhi dir;
    Relative_path.set_path_prefix Relative_path.Tmp dir;
    let backend =
      Hh_server_provider_backend.make
        (Decl_fold_options.from_global_options Global_options.default)
        (Decl_parser_options.from_parser_options Parser_options.default)
    in
    Provider_backend.set_rust_backend backend;
    let ctx =
      Provider_context.empty_for_tool
        ~popt:Parser_options.default
        ~tcopt:Global_options.default
        ~backend:(Provider_backend.get ())
        ~deps_mode:(Typing_deps_mode.InMemoryMode None)
    in
    let parse_file (suffix, contents) =
      let path = Relative_path.from_root ~suffix in
      (path, file_info path contents)
    in
    let file_infos = Relative_path.Map.of_list (List.map files ~f:parse_file) in
    let db_path = Path.to_string (Path.concat dir "naming.sqlite") in
    let saved = Naming_table.save (Naming_table.create file_infos) db_path in
    assert (List.is_empty saved.Naming_sqlite.errors);
    let baseline = Naming_table.load_from_sqlite ctx db_path in
    let check () =
      f { ctx; backend; baseline; file_infos };
      true
    in
    let cleanup () =
      let remove_file path info =
        let names = File_info.simplify info in
        Rust_provider_backend.Decl.remove_defs backend names;
        Rust_provider_backend.Decl.remove_old_defs backend names;
        Naming_provider.update
          ~backend:(Provider_context.get_backend ctx)
          ~path
          ~old_ids:(Some info.File_info.ids)
          ~new_ids:None
      in
      Relative_path.Map.iter file_infos ~f:remove_file;
      Naming_sqlite.free_db_cache ()
    in
    Exn.protect ~f:check ~finally:cleanup
  in
  Tempfile.with_real_tempdir run

let assert_winner_hashes
    (winner : File_info.t) (old_names : File_info.Old_names.t) : unit =
  let check ids hashes =
    Asserter.Int_asserter.assert_equals
      (List.length ids)
      (S_map.cardinal hashes)
      "all old symbols are retained";
    let check_id id =
      let expected = Option.value_exn id.File_info.decl_hash in
      Hash_asserter.assert_option_equals
        (Some expected)
        (S_map.find id.File_info.name hashes)
        ("old winning hash for " ^ id.File_info.name)
    in
    List.iter ids ~f:check_id
  in
  let { File_info.funs; classes; typedefs; consts; modules } =
    winner.File_info.ids
  in
  check funs old_names.File_info.Old_names.n_funs;
  check classes old_names.File_info.Old_names.n_classes;
  check typedefs old_names.File_info.Old_names.n_types;
  check consts old_names.File_info.Old_names.n_consts;
  check modules old_names.File_info.Old_names.n_modules

(** Old records for duplicate symbols carry the same winning hashes. Merging
    those records must preserve their symbol keys and matching hashes. *)
let test_merge_winner_hashes () : bool =
  let contents =
    "<?hh\nfunction winner_fun(): int { return 1; }\nclass WinnerClass {}\n"
    ^ "type WinnerType = int;\nconst int WINNER_CONST = 1;\n"
    ^ "new module WinnerModule {}\n"
  in
  let run env =
    (* The fixture's SQLite baseline contains only winner.php, which owns all
       five symbols in reverse naming. Parsing here does not populate decl heaps. *)
    let winner_path = Relative_path.from_root ~suffix:"winner.php" in
    let loser_path = Relative_path.from_root ~suffix:"loser.php" in
    let winner = Relative_path.Map.find env.file_infos winner_path in
    let loser = file_info loser_path contents in
    (* Add the duplicate to the forward overlay while reverse naming still
       selects winner.php. This bypasses normal naming-conflict tracking. *)
    let previous = Naming_table.update env.baseline loser_path loser in
    (* Include both conflicting files, as required by get_old_names_batch.
       The winner is unchanged and the loser removes its declarations. *)
    let snapshot =
      Server_incremental.get_old_names_batch
        env.ctx
        previous
        ~defs_per_file_parsed:
          (Relative_path.Map.of_list
             [(winner_path, winner); (loser_path, File_info.empty_t)])
    in
    Asserter.Int_asserter.assert_equals
      2
      (Relative_path.Map.cardinal snapshot)
      "both conflicting files belong to this snapshot";
    let winner_names = Relative_path.Map.find snapshot winner_path in
    let loser_names = Relative_path.Map.find snapshot loser_path in
    assert_winner_hashes winner winner_names;
    assert_winner_hashes winner loser_names;
    (* Matching hashes must survive merging old records from different files. *)
    assert_winner_hashes
      winner
      (File_info.Old_names.merge winner_names loser_names)
  in
  with_env [("winner.php", contents)] run

(** Exercise first-occurrence selection and declaration-kind matching in an
    old file's forward overlay. The first function/constant occurrences remain
    the expected definitions; a later duplicate must not supply their hashes.
    An explicitly unknown first hash must remain unknown, even when another
    occurrence or SQLite has a known hash.

    The class owns Guarded in the shared type namespace, so the losing typedef
    retains its name with an unknown hash while the class keeps its own hash.
    This is a direct helper test with synthetic metadata, including an injected
    [None] hash; it does not run naming or oldify declarations. *)
let test_overlay_first_hash () : bool =
  let contents =
    "<?hh\nclass Guarded {}\nfunction guarded_fun(): void {}\n"
    ^ "const int UNKNOWN = 1;\n"
  in
  let run env =
    let path = Relative_path.from_root ~suffix:"guarded.php" in
    (* Append duplicates after the baseline declarations. The first function
       returns void and the second returns int; the first constant is int and
       the second is string. The typedef also conflicts with the class. *)
    let info =
      file_info
        path
        (contents
        ^ "function guarded_fun(): int { return 1; }\ntype Guarded = int;\n"
        ^ "const string UNKNOWN = '';\n")
    in
    let ids = info.File_info.ids in
    (* Make only the selected first constant's hash unknown. The second
       occurrence and the original SQLite declaration still have known hashes. *)
    let consts =
      match ids.File_info.consts with
      | first :: rest -> { first with File_info.decl_hash = None } :: rest
      | [] -> failwith "expected repeated constant declarations"
    in
    let info = { info with File_info.ids = { ids with File_info.consts } } in
    (* Treat this metadata as the old contents of guarded.php. Reverse naming
       still selects the baseline bindings; only the forward overlay changes. *)
    let previous = Naming_table.update env.baseline path info in
    let snapshot =
      Server_incremental.get_old_names_batch
        env.ctx
        previous
        ~defs_per_file_parsed:(Relative_path.Map.singleton path info)
    in
    let old_names = Relative_path.Map.find snapshot path in
    (* Select the first occurrence, rather than the later int-returning function. *)
    let fun_id = List.hd_exn info.File_info.ids.File_info.funs in
    Hash_asserter.assert_option_equals
      fun_id.File_info.decl_hash
      (S_map.find "\\guarded_fun" old_names.File_info.Old_names.n_funs)
      "the first function occurrence supplies the old hash";
    (* Do not replace an unknown selected hash with a known duplicate or DB hash. *)
    Hash_asserter.assert_option_equals
      None
      (S_map.find "\\UNKNOWN" old_names.File_info.Old_names.n_consts)
      "the first constant's unknown hash is not replaced by a later or database hash";
    (* The type winner is a class. Neither its hash nor the losing typedef's
       own hash is a valid expected old typedef hash. *)
    Hash_asserter.assert_option_equals
      None
      (S_map.find "\\Guarded" old_names.File_info.Old_names.n_types)
      "a typedef cannot borrow the winning class hash";
    (* The class's matching kind allows its known hash to be retained. *)
    let class_id = List.hd_exn info.File_info.ids.File_info.classes in
    Hash_asserter.assert_option_equals
      class_id.File_info.decl_hash
      (S_map.find "\\Guarded" old_names.File_info.Old_names.n_classes)
      "the unique class retains its own hash"
  in
  with_env [("guarded.php", contents)] run

(** Recovering the saved baselines confirms fanout for the class and one
    function. The other function only moved. A caller that also depends on
    a removed function still needs checking in both scenarios. *)
let test_confirmed_fanout_after_remote_recovery () : bool =
  let saved =
    "<?hh\nclass Changed {}\nfunction changed_fun(int $x): void {}\n"
    ^ "function moved_fun(): void {}\nfunction removed_fun(): void {}\n"
  in
  let current =
    "<?hh\nfinal class Changed {}\nfunction changed_fun(string $x): void {}\n\n"
    ^ "function moved_fun(): void {}\n"
  in
  let run env =
    let ctx =
      Provider_context.map_tcopt
        env.ctx
        ~f:
          (Global_options.set
             ~tco_validate_old_decl_hashes:true
             ~tco_fetch_remote_old_decls:true
             ~tco_only_fetch_remote_old_decl_during_init:false
             ~tco_remote_old_decl_fetching_include_non_class:true)
    in
    let path = Relative_path.from_root ~suffix:"defs.php" in
    let saved_info = Relative_path.Map.find env.file_infos path in
    let old_names = File_info.Old_names.of_ids saved_info.ids in
    let current_info = file_info path current in
    let new_names = File_info.simplify current_info in
    let root = Relative_path.path_of_prefix Relative_path.Root in
    let fixture = Filename.concat root ".hh_remote_old_decls_test" in
    Sys_utils.mkdir_p fixture;
    Sys_utils.write_file ~file:(Filename.concat fixture "defs.php") saved;
    (* Remote_old_decl_client reads these settings from the process environment.
       HH_TEST_MODE enables local fixtures and HH_LOCALCONF_PATH tells it where
       to find .hh_remote_old_decls_test, so the test can exercise remote
       recovery without fetching the saved file from CAS. *)
    Unix.putenv "HH_TEST_MODE" "1";
    Unix.putenv "HH_LOCALCONF_PATH" root;
    (* A lazy read caches the edited file before its change notification. *)
    Sys_utils.write_file ~file:(Relative_path.to_absolute path) current;
    let cache_current_decls () =
      let cached =
        Rust_provider_backend.Decl.get_shallow_class
          env.backend
          None
          "\\Changed"
      in
      assert (Option.is_some cached)
    in
    cache_current_decls ();
    let open Typing_deps in
    let mode = Provider_context.get_deps_mode ctx in
    let class_ = Dep.Type "\\Changed" in
    let changed_fun = Dep.Fun "\\changed_fun" in
    let removed_fun = Dep.Fun "\\removed_fun" in
    let uses_class = Dep.Fun "\\uses_class" in
    let uses_changed = Dep.Fun "\\uses_changed" in
    let uses_both = Dep.Fun "\\uses_both" in
    (* uses_both is independently selected by removing removed_fun. *)
    add_idep mode uses_class class_;
    add_idep mode uses_changed changed_fun;
    add_idep mode uses_both changed_fun;
    add_idep mode uses_both removed_fun;
    flush_deps mode;
    let equal_count =
      Old_decl_provider.mismatched_old_decl_equal_to_current_count
    in
    let confirmed_count =
      Old_decl_provider.mismatched_old_decl_confirmed_fanout_count
    in
    let equal_before = equal_count () in
    let confirmed_before = confirmed_count () in
    let redeclare ?(other_files = Relative_path.Map.empty) old_names =
      let defs =
        Relative_path.Map.add
          other_files
          ~key:path
          ~data:Decl_compare.VersionedNames.{ old_names; new_names }
      in
      Decl_redecl_service.redo_type_decl
        ctx
        ~during_init:false
        None
        ~type_check_testing_hooks:None
        ~bucket_size:1
        (fun _ -> new_names.n_classes)
        ~previously_oldified_defs:File_info.empty_names
        ~defs
    in
    let result = redeclare old_names in
    Asserter.Int_asserter.assert_equals
      3
      (equal_count () - equal_before)
      "all three rejected cached decls equal the current versions";
    Asserter.Int_asserter.assert_equals
      2
      (confirmed_count () - confirmed_before)
      "only the recovered class and changed function trigger fanout";
    let assert_deps expected actual message =
      let sorted_hashes deps =
        List.map deps ~f:Dep.to_hex_string |> List.sort ~compare:String.compare
      in
      Asserter.String_asserter.assert_list_equals
        (sorted_hashes (List.map expected ~f:Dep.make))
        (sorted_hashes (DepSet.elements actual))
        message
    in
    assert_deps
      [class_; changed_fun; removed_fun]
      result.fanout.changed
      "production changed declarations";
    assert_deps
      [class_; uses_class; uses_changed; uses_both]
      result.fanout.to_recheck
      "production fanout";
    let expect_recomputed = function
      | Fanout.Recomputed fanout -> fanout
      | Fanout.Same_as_actual -> failwith "expected recomputed fanout"
    in
    let hypothetical = expect_recomputed result.fanout_with_stale_decls in
    assert_deps [removed_fun] hypothetical.changed "ordinary change";
    assert_deps [uses_both] hypothetical.to_recheck "ordinary fanout";
    (* uses_class and uses_both live in the same file. The latter keeps
       shared.php in the recheck set even if the class change is hidden. *)
    let resolve diagnostics =
      let env =
        Server_env_build.make_env
          ~init_id:"test"
          ~deps_mode:mode
          ~diagnostics
          Server_config.default_config
      in
      let reparsed = Relative_path.Set.singleton path in
      let to_recheck =
        Server_incremental.get_files_to_recheck
          ctx
          env
          result.fanout
          ~reparsed
          ~diagnostics
      in
      let candidates =
        Server_incremental.potentially_missed_files
          ctx
          ~reparsed
          ~diagnostics
          ~to_recheck
          ~fanout_with_stale_decls:result.fanout_with_stale_decls
      in
      (to_recheck, candidates)
    in
    let (actual, candidates) = resolve Diagnostics.empty in
    let shared = Relative_path.from_root ~suffix:"shared.php" in
    let unique = Relative_path.from_root ~suffix:"unique.php" in
    assert (Relative_path.Set.mem actual shared);
    assert (Relative_path.Set.mem actual unique);
    assert (not (Relative_path.Set.mem candidates shared));
    assert (Relative_path.Set.mem candidates unique);

    (* A previous diagnostic pointing into defs.php independently schedules
       unique.php, as does a dependency on the file itself. *)
    let stale =
      User_diagnostic.make_err
        4110
        (Pos.make_from path, "stale")
        []
        Explanation.empty
    in
    let (_, candidates) =
      resolve (Diagnostics.from_file_diagnostic_list [(unique, stale)])
    in
    assert (not (Relative_path.Set.mem candidates unique));
    add_idep mode uses_changed (Dep.File path);
    flush_deps mode;
    let (_, candidates) = resolve Diagnostics.empty in
    assert (not (Relative_path.Set.mem candidates unique));

    (* An ordinary class removal also schedules uses_class. A separate batch
       removes a function used by unique.php. Ten files trigger the multiworker
       path, and a bucket size of one puts each file in its own batch. With
       workers = None, Multi_worker.call runs the jobs and merges their results
       sequentially in-process without spawning worker processes. *)
    let removed = Dep.Fun "\\removed_in_other_batch" in
    let removed_class = Dep.Type "\\Removed" in
    add_idep mode uses_class removed_class;
    add_idep mode uses_changed removed;
    flush_deps mode;
    let deleted_file index =
      let suffix = Printf.sprintf "deleted%d.php" index in
      let deleted_path = Relative_path.from_root ~suffix in
      let old_names =
        if index = 0 then
          let source =
            "<?hh\nclass Removed {}\nfunction removed_in_other_batch(): void {}"
          in
          File_info.Old_names.of_ids (file_info deleted_path source).ids
        else
          File_info.Old_names.empty
      in
      ( deleted_path,
        Decl_compare.VersionedNames.
          { old_names; new_names = File_info.empty_names } )
    in
    let other_files = Relative_path.Map.of_list (List.init 9 ~f:deleted_file) in
    (* The first redeclaration invalidated the changed class. Recreate the
       same stale cache before repeating the edit across batches. *)
    cache_current_decls ();
    let batched = redeclare ~other_files old_names in
    assert_deps
      [class_; removed_class; uses_class; uses_changed; uses_both]
      batched.fanout.to_recheck
      "production fanout includes both classes";
    let hypothetical = expect_recomputed batched.fanout_with_stale_decls in
    assert_deps
      [removed_class; uses_class; uses_changed; uses_both]
      hypothetical.to_recheck
      "overlap across classes and worker batches";
    (* The next iteration has a matching cache for the current file. *)
    cache_current_decls ();
    let unchanged = redeclare (File_info.Old_names.of_ids current_info.ids) in
    match unchanged.fanout_with_stale_decls with
    | Fanout.Same_as_actual -> ()
    | Fanout.Recomputed _ ->
      failwith "expected to reuse fanout when the cached decls are up to date"
  in
  with_env
    [
      ("defs.php", saved);
      ( "shared.php",
        "<?hh\nfunction uses_class(): void {}\nfunction uses_both(): void {}" );
      ("unique.php", "<?hh\nfunction uses_changed(): void {}");
    ]
    run

(** Only completed checks caused solely by the recovered changes count.
    Each source file contributes at most one unsuppressed typing error hit. *)
let test_missed_file_counts () : bool =
  let path suffix = Relative_path.from_root ~suffix in
  let pending = path "pending.php" in
  let redeclared = path "redeclared.php" in
  let cancelled = path "cancelled.php" in
  let error = path "error.php" in
  let suppressed = path "suppressed.php" in
  let warning = path "warning.php" in
  let parse = path "parse.php" in
  let candidates =
    Relative_path.Set.of_list
      [pending; redeclared; cancelled; error; suppressed; warning; parse]
  in
  let typing_error ?(is_fixmed = false) file message =
    let claim = (Pos.make_from file, message) in
    (file, User_diagnostic.make_err ~is_fixmed 4110 claim [] Explanation.empty)
  in
  let diagnostics =
    Diagnostics.from_file_diagnostic_list
      [
        typing_error error "first";
        typing_error error "second";
        typing_error cancelled "old error";
        typing_error ~is_fixmed:true suppressed "suppressed";
        ( warning,
          User_diagnostic.make_warning
            12001
            (Pos.make_from warning, "warning")
            [] );
        ( parse,
          User_diagnostic.make_err
            1002
            (Pos.make_from parse, "parse")
            []
            Explanation.empty );
      ]
  in
  let old_diagnostics =
    Diagnostics.from_file_diagnostic_list
      [
        typing_error pending "pending";
        typing_error redeclared "redeclared";
        typing_error cancelled "cancelled";
        typing_error ~is_fixmed:true suppressed "old suppressed";
      ]
  in
  let counts =
    Server_incremental.missed_file_counts
      ~potentially_missed_files:candidates
      ~pending:(Relative_path.Set.singleton pending)
      ~redeclared:(Relative_path.Set.singleton redeclared)
      ~files_checked:(Relative_path.Set.remove candidates cancelled)
      ~old_diagnostics
      ~diagnostics
  in
  Asserter.Int_asserter.assert_equals
    4
    counts.total
    "exclude pending, redeclared and cancelled files";
  Asserter.Int_asserter.assert_equals
    1
    counts.with_errors
    "only one file has visible typing errors";
  Asserter.Int_asserter.assert_equals
    1
    counts.with_new_errors
    "two new typing errors in one file count once";
  Asserter.Int_asserter.assert_equals
    0
    counts.with_cleared_errors
    "excluded files and suppressed errors cannot contribute cleared errors";
  true

(** Compare errors within a file, including edits that replace one error
    with another of the same code, or leave another error in place. *)
let test_missed_file_error_changes () : bool =
  let file = Relative_path.from_root ~suffix:"dependent.php" in
  let files = Relative_path.Set.singleton file in
  let diagnostics messages =
    let make_error message =
      let claim = (Pos.make_from file, message) in
      (file, User_diagnostic.make_err 4110 claim [] Explanation.empty)
    in
    Diagnostics.from_file_diagnostic_list (List.map messages ~f:make_error)
  in
  let check before after ~with_errors ~added ~cleared =
    let counts =
      Server_incremental.missed_file_counts
        ~potentially_missed_files:files
        ~pending:Relative_path.Set.empty
        ~redeclared:Relative_path.Set.empty
        ~files_checked:files
        ~old_diagnostics:(diagnostics before)
        ~diagnostics:(diagnostics after)
    in
    let scenario =
      String.concat ~sep:"," before ^ " -> " ^ String.concat ~sep:"," after
    in
    let assert_count = Asserter.Int_asserter.assert_equals in
    assert_count 1 counts.total scenario;
    assert_count with_errors counts.with_errors (scenario ^ " with errors");
    assert_count added counts.with_new_errors (scenario ^ " added");
    assert_count cleared counts.with_cleared_errors (scenario ^ " cleared")
  in
  check ["X"] ["X"] ~with_errors:1 ~added:0 ~cleared:0;
  check ["X"] ["Y"] ~with_errors:1 ~added:1 ~cleared:1;
  check ["X"] ["X"; "Y"] ~with_errors:1 ~added:1 ~cleared:0;
  check ["X"; "Y"] ["Y"] ~with_errors:1 ~added:0 ~cleared:1;
  check ["X"; "Y"] [] ~with_errors:0 ~added:0 ~cleared:1;
  true

let () =
  let config =
    {
      Shared_mem.default_config with
      Shared_mem.shm_use_sharded_hashtbl = true;
      shm_cache_size = 2 * 1024 * 1024 * 1024;
      global_size = 1024 * 1024;
      heap_size = 1024 * 1024;
      hash_table_pow = 12;
      shm_dirs = [];
      shm_min_avail = 0;
    }
  in
  let (_ : Shared_mem.handle) = Shared_mem.init config ~num_workers:0 in
  Server_progress.disable ();
  Event_logger.init_fake ();
  Unit_test.run_all
    [
      ("missed file counts", test_missed_file_counts);
      ("missed file error changes", test_missed_file_error_changes);
      ("merge winner hashes", test_merge_winner_hashes);
      ("overlay first hash", test_overlay_first_hash);
      ( "confirmed fanout after remote recovery",
        test_confirmed_fanout_after_remote_recovery );
    ]
