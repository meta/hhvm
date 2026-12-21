(*
 * Copyright (c) Facebook, Inc. and its affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *
 *)

open Hh_prelude
open Shallow_decl_defs

type 'a old_decl =
  | Available of 'a
  | Missing
  | Rejected of {
      equal_to_current: bool;
          (** For telemetry only. True when incremental validation found the
              rejected cached decl structurally equal to the current decl. *)
    }

let old_decl_of_option (decl : 'a option) : 'a old_decl =
  match decl with
  | Some decl -> Available decl
  | None -> Missing

let old_decl_to_option (decl : 'a old_decl) : 'a option =
  match decl with
  | Available decl -> Some decl
  | Missing
  | Rejected _ ->
    None

let mismatch_equal_to_current_metric = "mismatched_old_decl_equal_to_current"

let mismatched_old_decl_equal_to_current_count () : int =
  Measure.get_count mismatch_equal_to_current_metric
  |> Option.value ~default:0.
  |> Int.of_float

let confirmed_fanout_metric = "mismatched_old_decl_confirmed_fanout"

let mismatched_old_decl_confirmed_fanout_count () : int =
  Measure.get_count confirmed_fanout_metric
  |> Option.value ~default:0.
  |> Int.of_float

let record_confirmed_fanout () : unit =
  Measure.sample confirmed_fanout_metric 1.

(* When validation is enabled, we only use a cached old decl if its decl hash
   matches the one we are expecting. *)
let validate_old_decls
    (ctx : Provider_context.t)
    ~(during_init : bool)
    ~(get_current_decl : string -> 'a option)
    (expected_hashes : File_info.Decl_hash.t option S_map.t)
    (decls : 'a Rust_provider_backend.decl_with_hash option S_map.t) :
    'a old_decl S_map.t =
  if
    Typechecker_options.validate_old_decl_hashes
      (Provider_context.get_tcopt ctx)
  then
    let get_decl name stored_decl =
      match
        (stored_decl, Option.join (S_map.find_opt name expected_hashes))
      with
      | (None, _) -> Missing
      | (Some { Rust_provider_backend.decl; hash }, Some expected_hash)
        when File_info.Decl_hash_short.equal
               hash
               (File_info.Decl_hash_short.of_decl_hash expected_hash) ->
        Available decl
      | (Some { Rust_provider_backend.decl; _ }, Some _) ->
        let equal_to_current =
          (not during_init)
          && Option.exists (get_current_decl name) ~f:(Poly.equal decl)
        in
        if equal_to_current then
          Measure.sample mismatch_equal_to_current_metric 1.;
        Rejected { equal_to_current }
      | (Some _, None) -> Rejected { equal_to_current = false }
    in
    S_map.mapi get_decl decls
  else
    let get_decl stored_decl =
      match stored_decl with
      | Some { Rust_provider_backend.decl; hash = _ } -> Available decl
      | None -> Missing
    in
    S_map.map get_decl decls

(** We only load a decl remotely if the hash we are expecting to have (per
    [VersionedNames]) matches the hash of the decl in the saved state. That's
    how we know that the old decl is indeed equivalent to the saved state
    version. This rules out the case where we didn't find an old decl in the
    heap because it was evicted, but the decl had changed w.r.t. the saved state
    prior to being evicted. *)
let can_use_saved_state_decl
    (ctx : Provider_context.t)
    (dep : Typing_deps.Dep.dependent Typing_deps.Dep.variant)
    (expected_hash : File_info.Decl_hash.t option) : bool =
  match (expected_hash, Remote_old_decl_client.Utils.db_path_of_ctx ~ctx) with
  | (Some expected_hash, Some db_path) ->
    (match Remote_old_decl_client.Utils.dep_to_decl_hash_opt ~dep ~db_path with
    | None -> false
    | Some saved_hash ->
      File_info.Decl_hash.equal
        expected_hash
        (File_info.Decl_hash.from_naming_table (Int64.of_string saved_hash)))
  | (None, _) ->
    (* We have no reference hash. Conservatively reject fetching an old version
       for the decl. *)
    false
  | _ -> false

let fetch_remote_old_decl_flag (ctx : Provider_context.t) =
  Typechecker_options.fetch_remote_old_decls (Provider_context.get_tcopt ctx)

let only_fetch_remote_old_decl_during_init (ctx : Provider_context.t) =
  Typechecker_options.only_fetch_remote_old_decl_during_init
    (Provider_context.get_tcopt ctx)

let fetch_remote_old_decls ctx ~during_init =
  fetch_remote_old_decl_flag ctx
  && ((not (only_fetch_remote_old_decl_during_init ctx)) || during_init)

let fetch_missing_old_classes_remotely ctx ~during_init ~old_names old_classes =
  if fetch_remote_old_decls ctx ~during_init then
    let should_fetch name old_class =
      match old_class with
      | Available _ -> false
      | Missing -> true
      | Rejected _ ->
        let expected_hash =
          Option.join
            (S_map.find_opt name old_names.File_info.Old_names.n_classes)
        in
        can_use_saved_state_decl ctx (Typing_deps.Dep.Type name) expected_hash
    in
    let missing_old_classes =
      S_map.filter should_fetch old_classes
      |> S_map.keys
      |> List.map ~f:(fun name -> Typing_deps.Dep.Type name)
    in
    let add_remote_class acc decl =
      match decl with
      | NClass (name, cls) -> S_map.add name (Available cls) acc
      | NFun _
      | NTypedef _
      | NConst _
      | NModule _ ->
        acc
    in
    let remote_old_classes =
      List.fold
        (Remote_old_decl_client.fetch_old_decls ~ctx missing_old_classes)
        ~init:S_map.empty
        ~f:add_remote_class
    in
    let recovered = ref S_set.empty in
    let combine name local remote =
      match local with
      | Missing -> Some remote
      | Rejected { equal_to_current } ->
        if equal_to_current then recovered := S_set.add name !recovered;
        Some remote
      | Available _ -> Some local
    in
    let classes = S_map.union old_classes remote_old_classes ~combine in
    (classes, !recovered)
  else
    (old_classes, S_set.empty)

let get_old_classes_batch
    (ctx : Provider_context.t)
    ~during_init
    ~(old_names : File_info.Old_names.t)
    (names : S_set.t) : shallow_class option S_map.t * S_set.t =
  match Provider_context.get_backend ctx with
  | Provider_backend.Pessimised_shared_memory _
  | Provider_backend.Analysis ->
    failwith "invalid"
  (* TODO(sf, 2022-10-20): Reduce duplication between the following two cases. *)
  | Provider_backend.Rust_provider_backend be ->
    let (old_classes, _funs, _typedefs, _consts, _modules) =
      Rust_provider_backend.Decl.get_old_defs
        be
        File_info.{ empty_names with n_classes = names }
    in
    let old_classes =
      validate_old_decls
        ctx
        ~during_init
        ~get_current_decl:(Rust_provider_backend.Decl.get_shallow_class be None)
        old_names.n_classes
        old_classes
    in
    let (old_classes, recovered) =
      fetch_missing_old_classes_remotely ctx ~during_init ~old_names old_classes
    in
    (S_map.map old_decl_to_option old_classes, recovered)
  | Provider_backend.Shared_memory ->
    let old_classes =
      S_map.map
        old_decl_of_option
        (Shallow_classes_heap.Classes.get_old_batch names)
    in
    let (old_classes, recovered) =
      fetch_missing_old_classes_remotely ctx ~during_init ~old_names old_classes
    in
    (S_map.map old_decl_to_option old_classes, recovered)
  | Provider_backend.Local_memory _ ->
    failwith "get_old_classes_batch not implemented for Local_memory"

let fetch_missing_old_non_classes_remotely
    (ctx : Provider_context.t)
    ~(during_init : bool)
    ~(old_names : File_info.Old_names.t)
    (old_decls :
      fun_decl old_decl S_map.t
      * typedef_decl old_decl S_map.t
      * const_decl old_decl S_map.t
      * module_decl old_decl S_map.t) :
    (fun_decl old_decl S_map.t
    * typedef_decl old_decl S_map.t
    * const_decl old_decl S_map.t
    * module_decl old_decl S_map.t)
    * Typing_deps.Dep.t list =
  let (old_funs, old_types, old_consts, old_modules) = old_decls in
  if
    Typechecker_options.remote_old_decl_fetching_include_non_class
      (Provider_context.get_tcopt ctx)
    && fetch_remote_old_decls ctx ~during_init
  then
    let add_missing_deps make_dep old_hashes old_decls deps =
      let add_missing name decl deps =
        match decl with
        | Available _ -> deps
        | Missing
        | Rejected _ ->
          let expected_hash = Option.join (S_map.find_opt name old_hashes) in
          let dep = make_dep name in
          if can_use_saved_state_decl ctx dep expected_hash then
            dep :: deps
          else
            deps
      in
      S_map.fold add_missing old_decls deps
    in
    let missing_deps =
      let open Typing_deps in
      let deps =
        add_missing_deps
          (fun name -> Dep.Fun name)
          old_names.File_info.Old_names.n_funs
          old_funs
          []
      in
      let deps =
        add_missing_deps
          (fun name -> Dep.Type name)
          old_names.File_info.Old_names.n_types
          old_types
          deps
      in
      let deps =
        add_missing_deps
          (fun name -> Dep.GConst name)
          old_names.File_info.Old_names.n_consts
          old_consts
          deps
      in
      add_missing_deps
        (fun name -> Dep.Module name)
        old_names.File_info.Old_names.n_modules
        old_modules
        deps
    in
    let recovered = ref [] in
    let add dep name decl map =
      (match S_map.find_opt name map with
      | Some (Rejected { equal_to_current = true }) ->
        recovered := Typing_deps.Dep.make dep :: !recovered
      | _ -> ());
      S_map.add name (Available decl) map
    in
    let add_remote_old_decl (funs, types, consts, modules) decl =
      let open Typing_deps in
      match decl with
      | NFun (name, decl) ->
        (add (Dep.Fun name) name decl funs, types, consts, modules)
      | NTypedef (name, decl) ->
        (funs, add (Dep.Type name) name decl types, consts, modules)
      | NConst (name, decl) ->
        (funs, types, add (Dep.GConst name) name decl consts, modules)
      | NModule (name, decl) ->
        (funs, types, consts, add (Dep.Module name) name decl modules)
      | NClass _ -> (funs, types, consts, modules)
    in
    let remote_old_decls =
      Remote_old_decl_client.fetch_old_decls ~ctx missing_deps
    in
    let decls =
      List.fold remote_old_decls ~init:old_decls ~f:add_remote_old_decl
    in
    (decls, !recovered)
  else
    (old_decls, [])

let get_old_non_classes_batch
    (ctx : Provider_context.t)
    ~(during_init : bool)
    ~(old_names : File_info.Old_names.t)
    ~(funs : S_set.t)
    ~(types : S_set.t)
    ~(consts : S_set.t)
    ~(modules : S_set.t) :
    fun_decl option S_map.t
    * typedef_decl option S_map.t
    * const_decl option S_map.t
    * module_decl option S_map.t
    * Typing_deps.Dep.t list =
  let old_decls =
    match Provider_backend.get () with
    | Provider_backend.Rust_provider_backend be ->
      let non_class_defs =
        File_info.
          {
            n_funs = funs;
            n_classes = S_set.empty;
            n_types = types;
            n_consts = consts;
            n_modules = modules;
          }
      in
      let (_classes, old_funs, old_types, old_consts, old_modules) =
        Rust_provider_backend.Decl.get_old_defs be non_class_defs
      in
      let validate get_current =
        validate_old_decls
          ctx
          ~during_init
          ~get_current_decl:(get_current be None)
      in
      let open Rust_provider_backend.Decl in
      ( validate get_fun old_names.n_funs old_funs,
        validate get_typedef old_names.n_types old_types,
        validate get_gconst old_names.n_consts old_consts,
        validate get_module old_names.n_modules old_modules )
    | _ ->
      ( S_map.map old_decl_of_option (Decl_heap.Funs.get_old_batch funs),
        S_map.map old_decl_of_option (Decl_heap.Typedefs.get_old_batch types),
        S_map.map old_decl_of_option (Decl_heap.GConsts.get_old_batch consts),
        S_map.map old_decl_of_option (Decl_heap.Modules.get_old_batch modules)
      )
  in
  let ((funs, types, consts, modules), recovered) =
    fetch_missing_old_non_classes_remotely ctx ~during_init ~old_names old_decls
  in
  ( S_map.map old_decl_to_option funs,
    S_map.map old_decl_to_option types,
    S_map.map old_decl_to_option consts,
    S_map.map old_decl_to_option modules,
    recovered )

let oldify_classes_batch (ctx : Provider_context.t) (names : S_set.t) : unit =
  match Provider_context.get_backend ctx with
  | Provider_backend.Pessimised_shared_memory _
  | Provider_backend.Analysis ->
    failwith "invalid"
  | Provider_backend.Rust_provider_backend _
  | Provider_backend.Shared_memory ->
    Shallow_classes_heap.Classes.oldify_batch names
  | Provider_backend.Local_memory _ ->
    failwith "oldify_classes_batch not implemented for Local_memory"

let remove_old_classes_batch (ctx : Provider_context.t) (names : S_set.t) : unit
    =
  match Provider_context.get_backend ctx with
  | Provider_backend.Pessimised_shared_memory _
  | Provider_backend.Analysis ->
    failwith "invalid"
  | Provider_backend.Rust_provider_backend _
  | Provider_backend.Shared_memory ->
    Shallow_classes_heap.Classes.remove_old_batch names
  | Provider_backend.Local_memory _ ->
    failwith "remove_old_classes_batch not implemented for Local_memory"
