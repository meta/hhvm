open Integration_test_base_types
open Server_env
module Test = Integration_test_base

let init_base_content =
  "<?hh
enum DynamicTemplateField : string {
  BRAND = 'brand';
  DESCRIPTION = 'description';
  // NAME = 'name';
}"

let err_base_content =
  "<?hh
enum DynamicTemplateField : string {
  BRAND = 'brand';
  DESCRIPTION = 'description';
  NAME = 'name';
}"

let make_disk_changes base_content =
  [
    ("base.php", base_content);
    ( "test.php",
      "<?hh // strict

function test(
  DynamicTemplateField $field,
): string {
  // Switch enforces enum exhaustiveness
  switch ($field) {
    case DynamicTemplateField::BRAND:
      return 'Brand';
    case DynamicTemplateField::DESCRIPTION:
      return 'Description';
  }
}"
    );
  ]

let diagnostics_to_string diagnostics =
  List.fold_left
    (fun str error ->
      str ^ (error |> User_diagnostic.to_absolute |> Diagnostics.to_string))
    ""
  @@ diagnostics

let () =
  let env =
    Test.setup_server
      ~hhi_files:(Hhi.get_raw_hhi_contents () |> Array.to_list)
      ()
  in
  (* Initially we expect no errors *)
  let (env, _) =
    Test.(
      run_loop_once
        env
        {
          default_loop_input with
          disk_changes = make_disk_changes init_base_content;
        })
  in
  let diagnostics = Diagnostics.get_sorted_diagnostic_list env.diagnostics in
  if diagnostics <> [] then
    Test.fail ("Expected no errors. Got:\n" ^ diagnostics_to_string diagnostics);

  (* We expect errors when we change base.php to err_base_content *)
  let (env, _) =
    Test.(
      run_loop_once
        env
        {
          default_loop_input with
          disk_changes = make_disk_changes err_base_content;
        })
  in
  let expected_diagnostics =
    Diagnostics.get_sorted_diagnostic_list env.diagnostics
  in
  if expected_diagnostics = [] then Test.fail "Expected there to be errors!";

  (* We reset the disk changes to the initial state. Should be no errors *)
  let (env, _) =
    Test.(
      run_loop_once
        env
        {
          default_loop_input with
          disk_changes = make_disk_changes init_base_content;
        })
  in
  let diagnostics = Diagnostics.get_sorted_diagnostic_list env.diagnostics in
  if diagnostics <> [] then
    Test.fail ("Expected no errors. Got:\n" ^ diagnostics_to_string diagnostics);

  (* We now change only base.php. We expect the same errors as before *)
  let (env, _) =
    Test.(
      run_loop_once
        env
        {
          default_loop_input with
          disk_changes = [("base.php", err_base_content)];
        })
  in
  let incremental_diagnostics =
    Diagnostics.get_sorted_diagnostic_list env.diagnostics
  in
  if incremental_diagnostics <> expected_diagnostics then
    Test.fail
      ("Incremental mode gave different errors than a full type check.\n\n"
      ^ "Full Type Check Errors:\n"
      ^ diagnostics_to_string expected_diagnostics
      ^ "\n"
      ^ "Incremental Mode Errors:\n"
      ^ diagnostics_to_string incremental_diagnostics)
