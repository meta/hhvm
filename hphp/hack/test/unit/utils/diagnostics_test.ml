(**
 * Tests documenting various invariants about the order of things coming out
 * of Diagnostics module. Some of them are __probably__ not necessary for
 * correctness, but if you break them you will still change a bunch of tests
 * outputs and will have to spend time wondering whether the changes are
 * significant or not.
 **)

open Hh_prelude

let diagnostic_list_to_string_buffer buf x =
  List.iter x ~f:(fun diagnostic ->
      Printf.bprintf
        buf
        "%s\n"
        (diagnostic |> User_diagnostic.to_absolute |> Diagnostics.to_string))

let diagnostic_list_to_string diagnostics =
  let buf = Buffer.create 1024 in
  diagnostic_list_to_string_buffer buf diagnostics;
  Buffer.contents buf

let create_path x = Relative_path.(create Root ("/" ^ x))

let error_in file =
  Diagnostics.add_diagnostic
    Parsing_error.(
      to_user_diagnostic
      @@ Parsing_error
           { pos = Pos.make_from (create_path file); msg = ""; quickfixes = [] })

let warning_in file =
  Diagnostics.add_diagnostic
    (User_diagnostic.make_warning
       1002
       (Pos.make_from (create_path file), "test warning")
       [])

let expect_error_in =
  Printf.sprintf
    "ERROR: File \"/%s\", line 0, characters 0-0:\n (Parsing[1002])\n\n"

let test_do () =
  let (diagnostics, ()) =
    Diagnostics.do_ (fun () ->
        error_in "A";
        error_in "B";
        ())
  in
  let expected = expect_error_in "A" ^ expect_error_in "B" in
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_diagnostic_list diagnostics |> diagnostic_list_to_string)
    "Diagnostics should be returned from do_ in the order they were added";
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_sorted_diagnostic_list diagnostics
    |> diagnostic_list_to_string)
    "get_sorted_diagnostic_list should sort errors by filename";
  true

let expected_unsorted =
  {|ERROR: File "/FileWithErrors.php", line 1, characters 4-7:
Duplicate record field `C2_Type` (NastCheck[3083])
  File "/C2", line 0, characters 0-0:
  Previous field is here

ERROR: File "/FileWithErrors.php", line 1, characters 4-7:
Duplicate record field `C1_Type` (NastCheck[3083])
  File "/C1", line 0, characters 0-0:
  Previous field is here

ERROR: File "/FileWithErrors.php", line 0, characters 0-0:
 (Parsing[1002])

ERROR: File "/FileWithErrors.php", line 1, characters 4-7:
Duplicate record field `C2_Type` (NastCheck[3083])
  File "/C2", line 0, characters 0-0:
  Previous field is here

ERROR: File "/FileWithErrors.php", line 1, characters 4-7:
Duplicate record field `C1_Type` (NastCheck[3083])
  File "/C1", line 0, characters 0-0:
  Previous field is here

|}

let expected_sorted =
  {|ERROR: File "/FileWithErrors.php", line 0, characters 0-0:
 (Parsing[1002])

ERROR: File "/FileWithErrors.php", line 1, characters 4-7:
Duplicate record field `C1_Type` (NastCheck[3083])
  File "/C1", line 0, characters 0-0:
  Previous field is here

ERROR: File "/FileWithErrors.php", line 1, characters 4-7:
Duplicate record field `C2_Type` (NastCheck[3083])
  File "/C2", line 0, characters 0-0:
  Previous field is here

|}

let test_get_sorted_diagnostic_list () =
  let (diagnostics, ()) =
    Diagnostics.do_ (fun () ->
        error_in "B";
        error_in "A";
        ())
  in
  let expected = expect_error_in "B" ^ expect_error_in "A" in
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_diagnostic_list diagnostics |> diagnostic_list_to_string)
    "Diagnostics should be returned from do_ in the order they were added";

  let expected = expect_error_in "A" ^ expect_error_in "B" in
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_sorted_diagnostic_list diagnostics
    |> diagnostic_list_to_string)
    "get_sorted_diagnostic_list should sort errors by filename";

  let file_with_errors = create_path "FileWithErrors.php" in
  let err_pos =
    Pos.make_from_lnum_bol_offset
      ~pos_file:file_with_errors
      ~pos_start:(1, 5, 8)
      ~pos_end:(2, 10, 12)
  in
  Printf.printf "%s" (Pos.print_verbose_relative err_pos);
  let container_pos1 =
    Pos.make_from (create_path "C1") |> Pos_or_decl.of_raw_pos
  in
  let container_pos2 =
    Pos.make_from (create_path "C2") |> Pos_or_decl.of_raw_pos
  in
  let (diagnostics, ()) =
    Diagnostics.do_with_context file_with_errors (fun () ->
        Diagnostics.add_diagnostic
          Nast_check_error.(
            to_user_diagnostic
            @@ Repeated_record_field_name
                 { pos = err_pos; name = "C2_Type"; prev_pos = container_pos2 });
        Diagnostics.add_diagnostic
          Nast_check_error.(
            to_user_diagnostic
            @@ Repeated_record_field_name
                 { pos = err_pos; name = "C1_Type"; prev_pos = container_pos1 });

        error_in "FileWithErrors.php";
        Diagnostics.add_diagnostic
          Nast_check_error.(
            to_user_diagnostic
            @@ Repeated_record_field_name
                 { pos = err_pos; name = "C2_Type"; prev_pos = container_pos2 });
        Diagnostics.add_diagnostic
          Nast_check_error.(
            to_user_diagnostic
            @@ Repeated_record_field_name
                 { pos = err_pos; name = "C1_Type"; prev_pos = container_pos1 });
        ())
  in
  Asserter.String_asserter.assert_equals
    expected_unsorted
    (Diagnostics.get_diagnostic_list diagnostics |> diagnostic_list_to_string)
    "Diagnostics should be returned in the order they were added";

  Asserter.String_asserter.assert_equals
    expected_sorted
    (Diagnostics.get_sorted_diagnostic_list diagnostics
    |> diagnostic_list_to_string)
    "get_sorted_diagnostic_list should sort errors by position, code, and warrant";

  true

let test_try () =
  let error_ref = ref None in
  let () =
    Diagnostics.try_
      (fun () ->
        error_in "A";
        error_in "B";
        ())
      (fun error ->
        error_ref := Some error;
        ())
  in
  let expected = expect_error_in "A" in
  match !error_ref with
  | None -> failwith "Expected error handler to run"
  | Some e ->
    Asserter.String_asserter.assert_equals
      expected
      (diagnostic_list_to_string [e])
      "Diagnostics.try_ should call the handler with first encountered error";
    true

let test_merge () =
  let (diagnostics1, ()) =
    Diagnostics.do_ (fun () ->
        error_in "A";
        error_in "B";
        ())
  in
  let (diagnostics2, ()) =
    Diagnostics.do_ (fun () ->
        error_in "C";
        error_in "D";
        ())
  in
  let diagnostics = Diagnostics.merge diagnostics1 diagnostics2 in
  let expected =
    expect_error_in "B"
    ^ expect_error_in "A"
    ^ expect_error_in "C"
    ^ expect_error_in "D"
  in
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_diagnostic_list diagnostics |> diagnostic_list_to_string)
    "Diagnostics.merge behaves like List.rev_append";

  let diagnostics = Diagnostics.merge diagnostics1 Diagnostics.empty in
  let expected = expect_error_in "B" ^ expect_error_in "A" in
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_diagnostic_list diagnostics |> diagnostic_list_to_string)
    "Diagnostics.merge behaves like List.rev_append";

  let diagnostics = Diagnostics.merge Diagnostics.empty diagnostics2 in
  let expected = expect_error_in "C" ^ expect_error_in "D" in
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_diagnostic_list diagnostics |> diagnostic_list_to_string)
    "Diagnostics.merge behaves like List.rev_append";
  true

let test_from_diagnostic_list () =
  let (diagnostics, ()) =
    Diagnostics.do_ (fun () ->
        error_in "A";
        error_in "B";
        ())
  in
  let diagnostics = Diagnostics.get_diagnostic_list diagnostics in
  let expected = diagnostic_list_to_string diagnostics in
  let diagnostics =
    Diagnostics.(diagnostics |> from_diagnostic_list |> get_diagnostic_list)
  in
  Asserter.String_asserter.assert_equals
    expected
    (diagnostics |> diagnostic_list_to_string)
    "get_diagnostic_list(from_diagnostic_list(x)) == x";
  Asserter.Bool_asserter.assert_equals
    true
    (Diagnostics.has_no_errors_or_warnings
       (Diagnostics.from_diagnostic_list []))
    "has_no_errors_or_warnings(from_diagnostic_list([])) == true";
  true

let test_phases () =
  let a_path = create_path "A" in
  let (diagnostics, ()) =
    Diagnostics.do_ (fun () ->
        Diagnostics.run_in_context a_path (fun () ->
            Diagnostics.add_diagnostic
              Parsing_error.(
                to_user_diagnostic
                @@ Parsing_error
                     { pos = Pos.make_from a_path; msg = ""; quickfixes = [] }));
        Diagnostics.run_in_context a_path (fun () ->
            Diagnostics.add_diagnostic
              Nast_check_error.(
                to_user_diagnostic
                @@ Entrypoint_arguments (Pos.make_from a_path)));
        ())
  in
  let expected =
    "ERROR: File \"/A\", line 0, characters 0-0:\n (Parsing[1002])\n\n"
    ^ "ERROR: File \"/A\", line 0, characters 0-0:
`__EntryPoint` functions cannot take arguments. (NastCheck[3085])\n\n"
  in
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_diagnostic_list diagnostics |> diagnostic_list_to_string)
    "Diagnostics from earlier phase should come first";
  true

let test_incremental_update () =
  let a_path = create_path "A" in
  let b_path = create_path "B" in
  let (foo_diagnostics_a, ()) =
    Diagnostics.do_with_context a_path (fun () ->
        error_in "foo1";
        error_in "foo2";
        ())
  in
  let (bar_diagnostics_a, ()) =
    Diagnostics.do_with_context a_path (fun () ->
        error_in "bar1";
        error_in "bar2";
        ())
  in
  let (baz_diagnostics_b, ()) =
    Diagnostics.do_with_context b_path (fun () ->
        error_in "baz1";
        error_in "baz2";
        ())
  in
  let diagnostics =
    Diagnostics.incremental_update
      ~old:foo_diagnostics_a
      ~new_:bar_diagnostics_a
      ~rechecked:(Relative_path.Set.singleton a_path)
  in
  let expected =
    "ERROR: File \"/bar2\", line 0, characters 0-0:\n (Parsing[1002])\n\n"
    ^ "ERROR: File \"/bar1\", line 0, characters 0-0:\n (Parsing[1002])\n\n"
  in
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_diagnostic_list diagnostics |> diagnostic_list_to_string)
    "Incremental update should overwrite foo error with bar.";

  let diagnostics =
    Diagnostics.incremental_update
      ~old:foo_diagnostics_a
      ~new_:baz_diagnostics_b
      ~rechecked:(Relative_path.Set.singleton b_path)
  in
  let expected =
    "ERROR: File \"/foo1\", line 0, characters 0-0:\n (Parsing[1002])\n\n"
    ^ "ERROR: File \"/foo2\", line 0, characters 0-0:\n (Parsing[1002])\n\n"
    ^ "ERROR: File \"/baz2\", line 0, characters 0-0:\n (Parsing[1002])\n\n"
    ^ "ERROR: File \"/baz1\", line 0, characters 0-0:\n (Parsing[1002])\n\n"
  in
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_diagnostic_list diagnostics |> diagnostic_list_to_string)
    "Incremental update should add baz error and leave foo error unchanged";

  let diagnostics =
    Diagnostics.incremental_update
      ~old:foo_diagnostics_a
      ~new_:Diagnostics.empty
      ~rechecked:(Relative_path.Set.singleton a_path)
  in
  Asserter.Bool_asserter.assert_equals
    true
    (Diagnostics.has_no_errors_or_warnings diagnostics)
    "Incremental update should clear errors if a rechecked file has no errors";
  true

let test_merge_into_current () =
  let (diagnostics1, ()) =
    Diagnostics.do_ (fun () ->
        error_in "A";
        error_in "B";
        error_in "C";
        error_in "D";
        error_in "E";
        error_in "F";
        ())
  in
  let expected =
    expect_error_in "A"
    ^ expect_error_in "B"
    ^ expect_error_in "C"
    ^ expect_error_in "D"
    ^ expect_error_in "E"
    ^ expect_error_in "F"
  in
  let error_message =
    "merge_into_current should behave as if the code that "
    ^ "generated errors was inlined at the callsite."
  in
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_diagnostic_list diagnostics1 |> diagnostic_list_to_string)
    error_message;

  let (sub_diagnostics, ()) =
    Diagnostics.do_ (fun () ->
        error_in "C";
        error_in "D";
        ())
  in
  let (diagnostics2, ()) =
    Diagnostics.do_ (fun () ->
        Diagnostics.merge_into_current sub_diagnostics;
        ())
  in
  let expected2 = expect_error_in "C" ^ expect_error_in "D" in
  Asserter.String_asserter.assert_equals
    expected2
    (Diagnostics.get_diagnostic_list diagnostics2 |> diagnostic_list_to_string)
    error_message;

  let (diagnostics, ()) =
    Diagnostics.do_ (fun () ->
        error_in "A";
        error_in "B";
        Diagnostics.merge_into_current sub_diagnostics;
        error_in "E";
        error_in "F";
        ())
  in
  Asserter.String_asserter.assert_equals
    expected
    (Diagnostics.get_diagnostic_list diagnostics |> diagnostic_list_to_string)
    error_message;
  true

(* Diagnostics.merge is called on very critical paths in Parsing_service,
 * Decl_redecl_service, and Typing_check_service to merge partial results from
 * workers. If it's too slow, it delays scheduling of more jobs, and hurts
 * parallelism rate. All those callsites pass the second argument as the
 * accumulator, so the runtime needs to be proportional to the size of first
 * argument. *)
let test_performance () =
  let n = 1000000 in
  let rec aux acc = function
    | 0 -> acc
    | n ->
      let path = string_of_int n ^ ".php" in
      let (diagnostics, ()) =
        Diagnostics.do_with_context (create_path path) (fun () -> error_in path)
      in
      (* note argument order: small first, big second *)
      aux (Diagnostics.merge diagnostics acc) (n - 1)
  in
  let diagnostics = aux Diagnostics.empty n in
  List.length (Diagnostics.get_diagnostic_list diagnostics) = n

(** Tests for has_no_errors: should return true when there are only warnings,
    false when there are actual errors *)
let test_has_no_errors () =
  Asserter.Bool_asserter.assert_equals
    true
    (Diagnostics.has_no_errors Diagnostics.empty)
    "has_no_errors(empty) == true";

  (* has_no_errors can be true when there are warnings *)
  let (warnings_only, ()) =
    Diagnostics.do_ (fun () ->
        warning_in "A";
        warning_in "B";
        ())
  in
  Asserter.Bool_asserter.assert_equals
    true
    (Diagnostics.has_no_errors warnings_only)
    "has_no_errors(warnings_only) == true";

  (* Errors with actual errors should have errors *)
  let (with_errors, ()) =
    Diagnostics.do_ (fun () ->
        error_in "A";
        ())
  in
  Asserter.Bool_asserter.assert_equals
    false
    (Diagnostics.has_no_errors with_errors)
    "has_no_errors(with_errors) == false";

  (* Errors with both warnings and errors should have errors *)
  let (mixed, ()) =
    Diagnostics.do_ (fun () ->
        warning_in "A";
        error_in "B";
        ())
  in
  Asserter.Bool_asserter.assert_equals
    false
    (Diagnostics.has_no_errors mixed)
    "has_no_errors(mixed) == false";
  true

(** Tests for has_no_errors_or_warnings: should return false when there are
    any errors OR warnings *)
let test_has_no_errors_or_warnings () =
  Asserter.Bool_asserter.assert_equals
    true
    (Diagnostics.has_no_errors_or_warnings Diagnostics.empty)
    "has_no_errors_or_warnings(empty) == true";

  let (warnings_only, ()) =
    Diagnostics.do_ (fun () ->
        warning_in "A";
        ())
  in
  Asserter.Bool_asserter.assert_equals
    false
    (Diagnostics.has_no_errors_or_warnings warnings_only)
    "has_no_errors_or_warnings(warnings_only) == false";

  let (with_errors, ()) =
    Diagnostics.do_ (fun () ->
        error_in "A";
        ())
  in
  Asserter.Bool_asserter.assert_equals
    false
    (Diagnostics.has_no_errors_or_warnings with_errors)
    "has_no_errors_or_warnings(with_errors) == false";

  (* Mixed warnings and errors should also return false *)
  let (mixed, ()) =
    Diagnostics.do_ (fun () ->
        warning_in "A";
        error_in "B";
        ())
  in
  Asserter.Bool_asserter.assert_equals
    false
    (Diagnostics.has_no_errors_or_warnings mixed)
    "has_no_errors_or_warnings(mixed) == false";
  true

(** Tests for currently_has_errors: should only detect actual errors,
    not warnings *)
let test_currently_has_errors () =
  (* No errors should mean currently_has_errors returns false *)
  let (_, no_errors_result) =
    Diagnostics.do_ (fun () -> Diagnostics.currently_has_errors ())
  in
  Asserter.Bool_asserter.assert_equals
    false
    no_errors_result
    "currently_has_errors() == false when no errors";

  (* Adding only warnings should not trigger currently_has_errors *)
  let (_, warnings_only_result) =
    Diagnostics.do_ (fun () ->
        warning_in "A";
        Diagnostics.currently_has_errors ())
  in
  Asserter.Bool_asserter.assert_equals
    false
    warnings_only_result
    "currently_has_errors() == false when only warnings";

  (* Adding errors should trigger currently_has_errors *)
  let (_, with_errors_result) =
    Diagnostics.do_ (fun () ->
        error_in "A";
        Diagnostics.currently_has_errors ())
  in
  Asserter.Bool_asserter.assert_equals
    true
    with_errors_result
    "currently_has_errors() == true when errors present";

  (* Adding warnings after errors should still show errors *)
  let (_, mixed_result) =
    Diagnostics.do_ (fun () ->
        error_in "A";
        warning_in "B";
        Diagnostics.currently_has_errors ())
  in
  Asserter.Bool_asserter.assert_equals
    true
    mixed_result
    "currently_has_errors() == true when errors and warnings present";
  true

(** Tests for run_and_check_for_errors: should only detect new actual errors,
    not new warnings *)
let test_run_and_check_for_errors () =
  (* No errors added should return false *)
  let (_, (_, had_errors)) =
    Diagnostics.do_ (fun () ->
        Diagnostics.run_and_check_for_errors (fun () -> ()))
  in
  Asserter.Bool_asserter.assert_equals
    false
    had_errors
    "run_and_check_for_errors returns false when no errors added";

  (* Adding only warnings should not trigger error detection *)
  let (_, (_, had_errors)) =
    Diagnostics.do_ (fun () ->
        Diagnostics.run_and_check_for_errors (fun () -> warning_in "A"))
  in
  Asserter.Bool_asserter.assert_equals
    false
    had_errors
    "run_and_check_for_errors returns false when only warnings added";

  (* Adding errors should trigger error detection *)
  let (_, (_, had_errors)) =
    Diagnostics.do_ (fun () ->
        Diagnostics.run_and_check_for_errors (fun () -> error_in "A"))
  in
  Asserter.Bool_asserter.assert_equals
    true
    had_errors
    "run_and_check_for_errors returns true when errors added";

  (* Adding both errors and warnings should trigger error detection *)
  let (_, (_, had_errors)) =
    Diagnostics.do_ (fun () ->
        Diagnostics.run_and_check_for_errors (fun () ->
            warning_in "A";
            error_in "B"))
  in
  Asserter.Bool_asserter.assert_equals
    true
    had_errors
    "run_and_check_for_errors returns true when errors and warnings added";
  true

(** Tests for try_no_errors: should return true when no errors,
    false when errors *)
let test_try_no_errors () =
  (* No errors should return true *)
  let result = Diagnostics.try_no_errors (fun () -> ()) in
  Asserter.Bool_asserter.assert_equals
    true
    result
    "try_no_errors returns true when no errors";

  (* Adding errors should return false *)
  let result = Diagnostics.try_no_errors (fun () -> error_in "A") in
  Asserter.Bool_asserter.assert_equals
    false
    result
    "try_no_errors returns false when errors added";
  true

let tests =
  [
    ("test", test_do);
    ("test_get_sorted_diagnostic_list", test_get_sorted_diagnostic_list);
    ("test_try", test_try);
    ("test_merge", test_merge);
    ("test_from_diagnostic_list", test_from_diagnostic_list);
    ("test_phases", test_phases);
    (* TODO T44055462 please amend test to maintain new invariants of diagnostic API
       "test_incremental_update", test_incremental_update; *)
    ("test_merge_into_current", test_merge_into_current);
    ("test_performance", test_performance);
    ("test_has_no_errors", test_has_no_errors);
    ("test_has_no_errors_or_warnings", test_has_no_errors_or_warnings);
    ("test_currently_has_errors", test_currently_has_errors);
    ("test_run_and_check_for_errors", test_run_and_check_for_errors);
    ("test_try_no_errors", test_try_no_errors);
  ]

let () =
  Relative_path.(set_path_prefix Root (Path.make "/"));
  Unit_test.run_all tests
