<?hh

// A loader path waives the strict-package check on loading a class by name,
// but not the class's module check, in every mode.
<<__EntryPoint>>
function loader_module_boundary_main(): void {
  require_once __DIR__."/enforced/InternalTarget.inc.php";
  require_once __DIR__."/loader/Loader.inc.php";

  try {
    echo StrictLoader\internal_static_method()."\n";
  } catch (Exception $exception) {
    echo "error: ".$exception->getMessage()."\n";
  }
}
