//// a.php
<?hh
// package pkg1
// The "always true" errors need package_allow_vacuous_checks=false (.exp.v2).

function nested_if(): void {
  if (package pkg2) {
    // Error: the enclosing if established pkg2
    if (package pkg2) {}
  }
}

function nested_if_includes(): void {
  if (package pkg3) {
    // Error: the enclosing if established pkg3, which includes pkg2
    if (package pkg2) {}

    // OK: pkg7 strictly includes pkg3
    if (package pkg7) {}
  }
}

function else_branch(): void {
  if (package pkg2) {
  } else {
    // OK: nothing established pkg3
    if (package pkg3) {}

    // OK: this one is always false, which isn't reported
    if (package pkg2) {}
  }

  // OK: after the if, pkg2 may or may not be deployed
  if (package pkg2) {}
}

function early_return(): void {
  if (!package pkg2) {
    return;
  }
  // Error: the early return established pkg2
  if (package pkg2) {}
}

function negated(): void {
  if (package pkg2) {
    // Error: negating it doesn't make it any less vacuous
    if (!package pkg2) {}
  }
}

function invariant_then_check(): void {
  invariant(package pkg3, 'needs pkg3');
  // Error: the invariant established pkg3
  if (package pkg3) {}

  // Error: pkg3 includes pkg2
  invariant(package pkg2, 'always true');
}

function conjunction(): void {
  // Error: the left operand established pkg2
  if (package pkg2 && package pkg2) {}

  // OK: the right operand only runs when pkg2 is missing
  if (package pkg2 || package pkg2) {}
}

function loop(): void {
  if (package pkg2) {
    while (true) {
      // Error: nothing in the loop undoes the enclosing check
      if (package pkg2) {}
    }
  }
}

function lambda(): void {
  if (package pkg2) {
    // Error: a lambda made here runs in the same deployment
    $f = () ==> package pkg2;
  }
}

function soft_include(): void {
  if (package pkg2) {
    // OK: pkg2 only soft-includes pkg2_soft
    if (package pkg2_soft) {}
  }
}

<<__RequirePackage('pkg2')>>
function require_package_then_check(): void {
  if (package pkg3) {
    // Reported once, for the __RequirePackage
    if (package pkg2) {}
  }
}

function file_package(): void {
  if (package pkg2) {
    // Reported once, for the file's own package
    if (package pkg1) {}
  }
}

function redundant_if_then_check(): void {
  if (package pkg3) {
    // Error: the enclosing if established pkg3, which includes pkg2
    if (package pkg2) {}
    // Not reported: the if above is always true, so its false branch is
    // unsatisfiable, and merging it drops pkg2 and pkg3 from the flow state
    if (package pkg2) {}
  }
}
