<?hh

function provenance_attempt(string $label, (function(): void) $load): void {
  echo $label."\n";
  try {
    $load();
    echo "ok\n";
  } catch (InvalidOperationException $_) {
    echo "rejected\n";
  }
}

// The function converting the name decides, even after its closure escapes the
// loader or the JIT inlines it into a caller from the other side.
<<__EntryPoint>>
function loader_provenance_main(): void {
  require_once __DIR__."/enforced/Targets.inc.php";
  require_once __DIR__."/notice/Targets.inc.php";
  require_once __DIR__."/loader/Provenance.inc.php";
  require_once __DIR__."/loose/Provenance.inc.php";

  // The JIT won't inline a call that always threw, so type_structure's
  // rejection here is a notice.
  set_error_handler((int $_errno, string $_message) ==> {
    echo "notice\n";
    return true;
  });

  $allowed =
    __hhvm_intrinsics\launder_value(nameof StrictEnforced\Allowed)."";
  $escaped = StrictLoader\make_classname_to_class();
  provenance_attempt("escaped-closure", () ==> $escaped($allowed));
  provenance_attempt(
    "inlined-loader:outside-caller",
    () ==> Loose\calls_inlined_loader($allowed),
  );
  provenance_attempt(
    "inlined-outside:loader-caller",
    () ==> StrictLoader\calls_inlined_outside_helper($allowed),
  );
  provenance_attempt(
    "type-structure:inlined-loader:outside-caller",
    () ==> Loose\calls_inlined_loader_type_structure(),
  );
  provenance_attempt(
    "type-structure:inlined-outside:loader-caller",
    () ==> StrictLoader\calls_inlined_outside_type_structure(),
  );
}
