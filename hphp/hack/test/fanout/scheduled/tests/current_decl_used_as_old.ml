(*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the "hack" directory of this source tree.
 *)

(* Lazy reads (loading declarations on demand from disk when they are not cached)
   can cache declarations from unprocessed edits. Their hashes must be checked
   against the indexed old declarations before using them as the baseline for
   fanout. Otherwise comparison sees the new signature on both sides and misses
   the change that earlier checks need to observe. *)

let int_definition = {|<?hh
function f(): int {
  return 1;
}
|}

let string_definition = {|<?hh
function f(): string {
  return 'value';
}
|}

let caller_contents = {|<?hh
function h(): void {
  f();
}
|}

(** Checking C loads an unprocessed change to f. Processing that change must
    still recheck B, whose result reflects f's previous signature. *)
let test_signature_change_hidden_by_cached_decl () =
  let scenario =
    Scheduled_fanout.
      {
        (* 1. Save and load a clean baseline where f returns int. The saved
           dependency graph records B's dependency on f, but declarations stay
           cold in the newly initialized server process. *)
        initial_files =
          [
            ("A.php", int_definition);
            ("B.php", {|<?hh
function g(): int {
  return f();
}
|});
            ("C.php", caller_contents);
          ];
        iterations =
          [
            (* First iteration: C observes A's edit before the server has
               processed A's change notification. *)
            {
              default_iteration with
              (* 2. Queue a comment-only edit to C. A and B still match the
                 saved state when this iteration begins. *)
              before_type_check =
                [
                  Write_file
                    ( "C.php",
                      caller_contents ^ "// Trigger an incremental check.\n" );
                ];
              disk_needs_parsing = ["C.php"];
              (* 3. Change f's signature after indexing C, before C's first
                 lookup of f. Only disk changes: A is not queued for parsing
                 until the next iteration, and naming still reflects old A. *)
              after_indexing = [Write_file ("A.php", string_definition)];
              after_redeclaring = [];
              cancelled_checks = [];
              type_check =
                [
                  (* 4. Checking C lazily reads A and caches f(): string.
                     C accepts either return type; B has not been rechecked. *)
                  Check { file = "C.php"; after_check = [] };
                  Remaining;
                ];
            };
            (* Second iteration: deliver the previously unprocessed A edit. *)
            {
              default_iteration with
              (* 5. Index A and redeclare f. The cached f(): string is oldified,
                 but its hash differs from the indexed f(): int baseline. It
                 must be rejected so missing-old-decl fanout selects B. *)
              disk_needs_parsing = ["A.php"];
              type_check = [Remaining];
            };
          ];
      }
  in
  (* 6. Both incremental and fresh checks must report B's incompatible return
     type, despite C having cached the new declaration before notification. *)
  Scheduled_fanout.run
    ~expected_diagnostics:[("B.php", 4110, "Invalid return type")]
    ~initialization:Saved_state
    scenario;
  true

(** Folding Child loads an unprocessed superclass change. Processing it must
    still recheck Caller. Unlike the function repro, this loads the changed
    declaration during redeclaration, before file type-checking begins.
    The two classes independently extend Superclass, so editing Child does not
    itself select Caller. *)
let test_signature_change_hidden_by_class_folding () =
  let child_contents = {|<?hh
class Child extends Superclass {}
|} in
  let scenario =
    Scheduled_fanout.
      {
        (* 1. Save and load a clean baseline with cold declaration caches.
           Child and Caller both extend Superclass, whose method returns int. The
           saved dependency graph includes Caller's use of that method. *)
        initial_files =
          [
            ( "parent.php",
              {|<?hh
class Superclass {
  public function parentMethod(): int {
    return 42;
  }
}
|}
            );
            ("child.php", child_contents);
            ( "caller.php",
              {|<?hh
class Caller extends Superclass {
  public function callIt(): int {
    return $this->parentMethod();
  }
}
|}
            );
          ];
        iterations =
          [
            (* First iteration: folding Child loads the changed parent before
               its own change notification has been processed. *)
            {
              default_iteration with
              (* 2. Queue only a comment-only edit to Child. Redeclaration will
                 fold its class, which has not yet been loaded in this process. *)
              before_type_check =
                [
                  Write_file
                    ( "child.php",
                      child_contents ^ "// Trigger an incremental check.\n" );
                ];
              disk_needs_parsing = ["child.php"];
              (* 3. Change the parent after indexing Child. Decl.make_env folds
                 Child before typing begins, lazily reading and caching the new
                 Superclass shallow declaration. The parent is outside this batch,
                 so its declaration is not oldified or compared yet. *)
              after_indexing =
                [
                  Write_file
                    ( "parent.php",
                      {|<?hh
class Superclass {
  public function parentMethod(): string {
    return 'hello';
  }
}
|}
                    );
                ];
              type_check = [Remaining];
            };
            (* Second iteration: process the parent's delayed notification. *)
            {
              default_iteration with
              (* 4. Oldify the parent's cached shallow declaration. Its hash
                 differs from the indexed baseline, so it must be rejected.
                 Missing-old-class fanout must select Caller and invalidate
                 folded declarations derived from the parent. *)
              disk_needs_parsing = ["parent.php"];
              type_check = [Remaining];
            };
          ];
      }
  in
  (* 5. Both incremental and fresh checks must report Caller's invalid return
     type after rejecting the unprocessed parent declaration as the baseline. *)
  Scheduled_fanout.run
    ~expected_diagnostics:[("caller.php", 4110, "Invalid return type")]
    ~initialization:Saved_state
    scenario;
  true

let () =
  Daemon.check_entry_point ();
  Unit_test.run_all
    [
      ( "signature_change_hidden_by_cached_decl",
        test_signature_change_hidden_by_cached_decl );
      ( "signature_change_hidden_by_class_folding",
        test_signature_change_hidden_by_class_folding );
    ]
