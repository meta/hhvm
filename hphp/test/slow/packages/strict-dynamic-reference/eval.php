<?hh

// Evaled code is in no package, even when a strict package's code evaluates it.
<<__EntryPoint>>
function eval_main(): void {
  require_once __DIR__."/enforced/EvalProvider.inc.php";
  eval_target_in_enforced();
  try {
    HH\classname_to_class(__hhvm_intrinsics\launder_value("EvalTarget")."");
    echo "allowed\n";
  } catch (InvalidOperationException $_) {
    echo "blocked\n";
  }
}
