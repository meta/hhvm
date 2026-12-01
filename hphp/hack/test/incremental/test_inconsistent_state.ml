open Integration_test_base_types
open Server_env
module Test = Integration_test_base

let init_disk_changes =
  [
    ( "base.php",
      "<?hh // strict
abstract class Base {
  public static function meth(): void {}
}"
    );
    ("parent.php", "<?hh // strict
abstract class ParentClass extends Base {
}");
    ( "achild.php",
      "<?hh // strict

class AChild extends ParentClass {
  public static function test(): void {
    $achild = new self();
    $achild->__meth();
  }

  private function __meth(): void {}
}
"
    );
  ]

let next_disk_changes =
  [
    ("base.php", "<?hh // strict
abstract class Base {
}
");
    ( "achild.php",
      "<?hh // strict

class AChild extends ParentClass {
  public static function test(): void {
    $achild = new self();
    $achild->meth();
  }

  private function meth(): void {}
}
"
    );
  ]

let diagnostics_to_string diagnostics =
  List.fold_left
    (fun str error ->
      str ^ (error |> User_diagnostic.to_absolute |> Diagnostics.to_string))
    ""
  @@ diagnostics

let () =
  let env = Test.setup_server () in
  let (env, _) =
    Test.(
      run_loop_once
        env
        { default_loop_input with disk_changes = init_disk_changes })
  in
  let diagnostics = Diagnostics.get_sorted_diagnostic_list env.diagnostics in
  if diagnostics <> [] then
    Test.fail ("Expected no errors. Got:\n" ^ diagnostics_to_string diagnostics);

  let (env, _) =
    Test.(
      run_loop_once
        env
        { default_loop_input with disk_changes = next_disk_changes })
  in
  let diagnostics = Diagnostics.get_sorted_diagnostic_list env.diagnostics in
  if diagnostics <> [] then
    Test.fail ("Expected no errors. Got:\n" ^ diagnostics_to_string diagnostics)
