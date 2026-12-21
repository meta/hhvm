(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *)

open Hh_prelude

let contents (return_type : string) : string =
  Printf.sprintf
    {|<?hh
class StoredClass { public function value(): %s {} }
function stored_fun(): %s {}
type StoredType = %s;
const %s STORED_CONST = 1;
new module StoredModule {}
|}
    return_type
    return_type
    return_type
    return_type

let parse (path : Relative_path.t) (text : string) :
    Direct_decl_parser.parsed_file_with_hashes =
  Direct_decl_parser.parse_and_hash_decls
    (Decl_parser_options.from_parser_options Parser_options.default)
    false
    path
    text

type test_env = {
  backend: Rust_provider_backend.t;
  path: Relative_path.t;
  parsed: Direct_decl_parser.parsed_file_with_hashes;
  names: File_info.names;
}

(** Isolate each test's declarations and naming entries while sharing the
    process's initialized shared-memory segment. Fixtures stay in memory. *)
let with_backend (f : test_env -> unit) : bool =
  let run dir =
    Relative_path.set_path_prefix Relative_path.Root dir;
    Relative_path.set_path_prefix Relative_path.Hhi dir;
    Relative_path.set_path_prefix Relative_path.Tmp dir;
    let backend =
      Hh_server_provider_backend.make
        (Decl_fold_options.from_global_options Global_options.default)
        (Decl_parser_options.from_parser_options Parser_options.default)
    in
    Rust_provider_backend.set backend;
    let path = Relative_path.from_root ~suffix:"stored.php" in
    let parsed = parse path (contents "int") in
    let names =
      File_info.simplify (Direct_decl_parser.decls_to_fileinfo path parsed)
    in
    let check () =
      f { backend; path; parsed; names };
      true
    in
    let cleanup () =
      Rust_provider_backend.Decl.remove_defs backend names;
      Rust_provider_backend.Decl.remove_old_defs backend names;
      Rust_provider_backend.Naming.Types.remove_batch
        backend
        (S_set.elements (S_set.union names.n_classes names.n_types));
      Rust_provider_backend.Naming.Funs.remove_batch
        backend
        (S_set.elements names.n_funs);
      Rust_provider_backend.Naming.Consts.remove_batch
        backend
        (S_set.elements names.n_consts);
      Rust_provider_backend.Naming.Modules.remove_batch
        backend
        (S_set.elements names.n_modules);
      Rust_provider_backend.File.remove_batch
        backend
        (Relative_path.Set.singleton path)
    in
    Exn.protect ~f:check ~finally:cleanup
  in
  Tempfile.with_real_tempdir run

let assert_current_decls
    (backend : Rust_provider_backend.t)
    (parsed : Direct_decl_parser.parsed_file_with_hashes) : unit =
  let open Shallow_decl_defs in
  let check (name, expected, _hash) =
    let actual =
      match expected with
      | Class _ ->
        Option.map
          (Rust_provider_backend.Decl.get_shallow_class backend None name)
          ~f:(fun decl -> Class decl)
      | Fun _ ->
        Option.map
          (Rust_provider_backend.Decl.get_fun backend None name)
          ~f:(fun decl -> Fun decl)
      | Typedef _ ->
        Option.map
          (Rust_provider_backend.Decl.get_typedef backend None name)
          ~f:(fun decl -> Typedef decl)
      | Const _ ->
        Option.map
          (Rust_provider_backend.Decl.get_gconst backend None name)
          ~f:(fun decl -> Const decl)
      | Module _ ->
        Option.map
          (Rust_provider_backend.Decl.get_module backend None name)
          ~f:(fun decl -> Module decl)
    in
    Asserter.Bool_asserter.assert_equals
      true
      (Poly.equal (Some expected) actual)
      ("current getter returns the bare declaration for " ^ name)
  in
  List.iter parsed.pfh_decls ~f:check

let assert_old_decls
    (backend : Rust_provider_backend.t)
    (names : File_info.names)
    (parsed : Direct_decl_parser.parsed_file_with_hashes)
    ~(present : bool) : unit =
  let open Shallow_decl_defs in
  let (classes, funs, typedefs, consts, modules) =
    Rust_provider_backend.Decl.get_old_defs backend names
  in
  let wrap kind value =
    let wrap_decl { Rust_provider_backend.decl; hash } =
      Rust_provider_backend.{ decl = kind decl; hash }
    in
    Option.map value ~f:wrap_decl
  in
  let check (name, expected_decl, expected_hash) =
    let actual =
      match expected_decl with
      | Class _ -> wrap (fun decl -> Class decl) (S_map.find name classes)
      | Fun _ -> wrap (fun decl -> Fun decl) (S_map.find name funs)
      | Typedef _ -> wrap (fun decl -> Typedef decl) (S_map.find name typedefs)
      | Const _ -> wrap (fun decl -> Const decl) (S_map.find name consts)
      | Module _ -> wrap (fun decl -> Module decl) (S_map.find name modules)
    in
    let matches =
      match actual with
      | None -> not present
      | Some { Rust_provider_backend.decl; hash } ->
        present
        && Poly.equal expected_decl decl
        && File_info.Decl_hash_short.equal
             (File_info.Decl_hash_short.of_decl_hash expected_hash)
             hash
    in
    Asserter.Bool_asserter.assert_equals
      true
      matches
      ("old getter preserves declaration and shortened parser hash for " ^ name)
  in
  List.iter parsed.pfh_decls ~f:check

(** Eager caching exposes bare decls through the OCaml fast paths, and
    oldification preserves each decl's hash independently of the new version. *)
let test_eager_oldification () : bool =
  let run { backend; path; parsed; names } =
    let (_ : Direct_decl_parser.parsed_file_with_hashes) =
      Rust_provider_backend.Decl.direct_decl_parse_and_cache
        backend
        path
        (contents "int")
    in
    (* These first reads cannot hit the OCaml declaration caches. *)
    assert_current_decls backend parsed;
    assert_old_decls backend names parsed ~present:false;
    Rust_provider_backend.Decl.oldify_defs backend names;
    let updated =
      Rust_provider_backend.Decl.direct_decl_parse_and_cache
        backend
        path
        (contents "string")
    in
    assert_current_decls backend updated;
    assert_old_decls backend names parsed ~present:true;
    Rust_provider_backend.Decl.remove_old_defs backend names;
    assert_old_decls backend names parsed ~present:false;
    assert_current_decls backend updated
  in
  with_backend run

(** Direct insertion computes the same per-declaration hashes as the parser,
    including the declaration-kind discriminator. *)
let test_direct_insertion () : bool =
  let run { backend; path = _; parsed; names } =
    let decls = List.map parsed.pfh_decls ~f:(fun (n, d, _) -> (n, d)) in
    Rust_provider_backend.Decl.add_shallow_decls backend decls;
    assert_current_decls backend parsed;
    Rust_provider_backend.Decl.oldify_defs backend names;
    assert_old_decls backend names parsed ~present:true
  in
  with_backend run

(** Lazy lookup retains hashes when it parses a file found through naming. *)
let test_lazy_insertion () : bool =
  let run { backend; path; parsed; names } =
    Rust_provider_backend.File.provide_file_for_tests
      backend
      path
      (contents "int");
    (* One naming entry suffices to trigger parsing and caching the whole file. *)
    let info = Direct_decl_parser.decls_to_fileinfo path parsed in
    let id = List.hd_exn info.File_info.ids.File_info.funs in
    Rust_provider_backend.Naming.Funs.add backend id.name id.pos;
    let (_ : Shallow_decl_defs.fun_decl option) =
      Rust_provider_backend.Decl.get_fun backend None id.name
    in
    assert_current_decls backend parsed;
    Rust_provider_backend.Decl.oldify_defs backend names;
    assert_old_decls backend names parsed ~present:true
  in
  with_backend run

(** Local changes isolate declaration/hash pairs in both current and old
    stores; popping restores the original pairs and current getter behavior. *)
let test_local_changes () : bool =
  let run { backend; path; parsed; names } =
    (* Local changes disable the fast path. The regular typedef getter uses
       naming to distinguish typedefs from classes before reading the store. *)
    let info = Direct_decl_parser.decls_to_fileinfo path parsed in
    let id = List.hd_exn info.File_info.ids.File_info.typedefs in
    Rust_provider_backend.Naming.Types.add
      backend
      id.name
      (id.pos, Naming_types.TTypedef);
    let (_ : Direct_decl_parser.parsed_file_with_hashes) =
      Rust_provider_backend.Decl.direct_decl_parse_and_cache
        backend
        path
        (contents "int")
    in
    Rust_provider_backend.Decl.oldify_defs backend names;
    let current =
      Rust_provider_backend.Decl.direct_decl_parse_and_cache
        backend
        path
        (contents "string")
    in
    Rust_provider_backend.push_local_changes backend;
    let check_local () =
      Rust_provider_backend.Decl.oldify_defs backend names;
      assert_old_decls backend names current ~present:true;
      let changed =
        Rust_provider_backend.Decl.direct_decl_parse_and_cache
          backend
          path
          (contents "bool")
      in
      assert_current_decls backend changed
    in
    let restore () = Rust_provider_backend.pop_local_changes backend in
    Exn.protect ~f:check_local ~finally:restore;
    assert_old_decls backend names parsed ~present:true;
    assert_current_decls backend current
  in
  with_backend run

let validation_context (backend : Rust_provider_backend.t) : Provider_context.t
    =
  Provider_backend.set_rust_backend backend;
  let tcopt =
    Global_options.set
      ~tco_fetch_remote_old_decls:false
      ~tco_validate_old_decl_hashes:true
      Global_options.default
  in
  Provider_context.empty_for_tool
    ~popt:Parser_options.default
    ~tcopt
    ~backend:(Provider_backend.get ())
    ~deps_mode:(Typing_deps_mode.InMemoryMode None)

let assert_validated_decls
    ?(during_init = false)
    (ctx : Provider_context.t)
    (names : File_info.names)
    (parsed : Direct_decl_parser.parsed_file_with_hashes)
    ~(old_names : File_info.Old_names.t)
    ~(present : bool) : unit =
  let open Shallow_decl_defs in
  let (classes, recovered_classes) =
    Old_decl_provider.get_old_classes_batch
      ctx
      ~during_init
      ~old_names
      names.n_classes
  in
  let (funs, typedefs, consts, modules, recovered) =
    Old_decl_provider.get_old_non_classes_batch
      ctx
      ~during_init
      ~old_names
      ~funs:names.n_funs
      ~types:names.n_types
      ~consts:names.n_consts
      ~modules:names.n_modules
  in
  assert (S_set.is_empty recovered_classes && List.is_empty recovered);
  let check (name, decl, _hash) =
    (* S_map.find also establishes that rejection retains the requested key. *)
    let actual =
      match decl with
      | Class _ -> Option.map (S_map.find name classes) ~f:(fun d -> Class d)
      | Fun _ -> Option.map (S_map.find name funs) ~f:(fun d -> Fun d)
      | Typedef _ ->
        Option.map (S_map.find name typedefs) ~f:(fun d -> Typedef d)
      | Const _ -> Option.map (S_map.find name consts) ~f:(fun d -> Const d)
      | Module _ -> Option.map (S_map.find name modules) ~f:(fun d -> Module d)
    in
    let expected =
      if present then
        Some decl
      else
        None
    in
    Asserter.Bool_asserter.assert_equals
      true
      (Poly.equal expected actual)
      ("old provider validates the declaration hash for " ^ name)
  in
  List.iter parsed.pfh_decls ~f:check

(** With validation enabled, all five kinds accept matching hashes and reject
    mismatched or unknown expectations. Disabling validation accepts mismatches. *)
let test_old_decl_hash_validation () : bool =
  let run { backend; path; parsed; names } =
    let ctx = validation_context backend in
    let info = Direct_decl_parser.decls_to_fileinfo path parsed in
    let old_names = File_info.Old_names.of_ids info.File_info.ids in
    (* Cache and oldify declarations whose hashes match the naming baseline. *)
    let (_ : Direct_decl_parser.parsed_file_with_hashes) =
      Rust_provider_backend.Decl.direct_decl_parse_and_cache
        backend
        path
        (contents "int")
    in
    Rust_provider_backend.Decl.oldify_defs backend names;
    assert_validated_decls ctx names parsed ~old_names ~present:true;
    let mismatched =
      let change hash =
        File_info.Decl_hash.from_naming_table
          (Stdlib.Int64.logxor
             (File_info.Decl_hash.to_int64 hash)
             Int64.min_value)
      in
      let change_hashes = S_map.map (Option.map ~f:change) in
      File_info.Old_names.
        {
          n_funs = change_hashes old_names.n_funs;
          n_classes = change_hashes old_names.n_classes;
          n_types = change_hashes old_names.n_types;
          n_consts = change_hashes old_names.n_consts;
          n_modules = change_hashes old_names.n_modules;
        }
    in
    assert_validated_decls ctx names parsed ~old_names:mismatched ~present:false;
    assert_validated_decls
      ctx
      names
      parsed
      ~old_names:(File_info.Old_names.of_names names)
      ~present:false;
    let disabled_ctx =
      Provider_context.map_tcopt
        ctx
        ~f:(Global_options.set ~tco_validate_old_decl_hashes:false)
    in
    assert_validated_decls
      disabled_ctx
      names
      parsed
      ~old_names:mismatched
      ~present:true
  in
  with_backend run

(** A known hash mismatch counts once per cached decl equal to its current
    value, including positions, during incremental validation. *)
let test_mismatched_old_decl_equal_to_current_count () : bool =
  let run { backend; path; parsed; names } =
    let ctx = validation_context backend in
    let old_text = contents "int" in
    (* All five expected decls differ from the cache. For the module, only
       its position changes when the preceding signatures get longer. *)
    let expected =
      Direct_decl_parser.decls_to_fileinfo path (parse path (contents "string"))
    in
    let old_names = File_info.Old_names.of_ids expected.ids in
    let cache text =
      let (_ : Direct_decl_parser.parsed_file_with_hashes) =
        Rust_provider_backend.Decl.direct_decl_parse_and_cache backend path text
      in
      ()
    in
    let count = Old_decl_provider.mismatched_old_decl_equal_to_current_count in
    let check
        ?(ctx = ctx)
        ?(during_init = false)
        ?(old_names = old_names)
        ?(present = false)
        expected_delta
        message =
      let before = count () in
      assert_validated_decls ~during_init ctx names parsed ~old_names ~present;
      Asserter.Int_asserter.assert_equals
        expected_delta
        (count () - before)
        message
    in
    cache old_text;
    Rust_provider_backend.Decl.oldify_defs backend names;
    check 0 "no current decl";
    cache old_text;
    check 5 "one identical current decl of each kind";
    let matching = Direct_decl_parser.decls_to_fileinfo path parsed in
    check
      ~old_names:(File_info.Old_names.of_ids matching.ids)
      ~present:true
      0
      "matching hashes";
    check ~during_init:true 0 "initialization";
    check
      ~old_names:(File_info.Old_names.of_names names)
      0
      "unknown expected hashes";
    let disabled =
      Provider_context.map_tcopt
        ctx
        ~f:(Global_options.set ~tco_validate_old_decl_hashes:false)
    in
    check ~ctx:disabled ~present:true 0 "disabled validation";
    (* Invalidate the current decl caches before reparsing the shifted file. *)
    Rust_provider_backend.Decl.remove_defs backend names;
    cache
      (String.substr_replace_first old_text ~pattern:"<?hh\n" ~with_:"<?hh\n\n");
    check 0 "even a position-only difference excludes a decl"
  in
  with_backend run

let () =
  let config =
    {
      Shared_mem.default_config with
      Shared_mem.shm_use_sharded_hashtbl = true;
      shm_cache_size = 2 * 1024 * 1024 * 1024;
      global_size = 1024;
      heap_size = 1024 * 1024;
      hash_table_pow = 12;
      shm_dirs = [];
      shm_min_avail = 0;
    }
  in
  let (_ : Shared_mem.handle) = Shared_mem.init config ~num_workers:0 in
  Event_logger.init_fake ();
  Unit_test.run_all
    [
      ("eager oldification", test_eager_oldification);
      ("direct insertion", test_direct_insertion);
      ("lazy insertion", test_lazy_insertion);
      ("local changes", test_local_changes);
      ("old declaration hash validation", test_old_decl_hash_validation);
      ( "count mismatched old decls equal to current",
        test_mismatched_old_decl_equal_to_current_count );
    ]
