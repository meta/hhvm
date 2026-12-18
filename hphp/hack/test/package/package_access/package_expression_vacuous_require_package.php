//// a.php
<?hh
// package pkg1
// The "always true" errors need package_allow_vacuous_checks=false (.exp.v2).

<<__RequirePackage('pkg2')>>
function requires_pkg2(): void {
  // Error: pkg2 is the required package
  if (package pkg2) {}
}

<<__RequirePackage('pkg2')>>
function requires_pkg2_negated(): void {
  // Error: negating it doesn't make it any less vacuous
  if (!package pkg2) {}
}

<<__RequirePackage('pkg2')>>
function requires_pkg2_lambda(): void {
  // Error: a lambda runs under its enclosing function's __RequirePackage
  $f = () ==> package pkg2;
}

<<__RequirePackage('pkg2')>>
function requires_pkg2_recheck(): void {
  // Error, pointing at the attribute
  if (package pkg2) {
    // Error, still pointing at the attribute rather than the enclosing if
    if (package pkg2) {}
  }
}

<<__RequirePackage('pkg2')>>
function requires_pkg2_after_redundant_if(): void {
  // Error: pkg2 is the required package
  if (package pkg2) {}
  // Not reported: the typing environment forgets pkg2 after the if above,
  // because its false branch is unsatisfiable
  if (package pkg2) {}
}

<<__RequirePackage('pkg2')>>
function requires_pkg2_ok(): void {
  // OK: pkg3 strictly includes pkg2, so it may or may not be deployed
  if (package pkg3) {}

  // OK: pkg2 only soft-includes pkg2_soft, which guarantees nothing
  if (package pkg2_soft) {}

  // Only the file-package error: pkg1 is this file's own package
  if (package pkg1) {}
}

<<__RequirePackage('pkg3')>>
function requires_pkg3(): void {
  // Error: pkg3 includes pkg2
  invariant(package pkg2, 'always true');

  // OK: pkg7 strictly includes pkg3
  if (package pkg7) {}
}

<<__SoftRequirePackage('pkg2')>>
function soft_requires_pkg2(): void {
  // OK: __SoftRequirePackage only logs, so pkg2 may be missing
  if (package pkg2) {}
}

function requires_nothing(): void {
  // OK: nothing guarantees pkg2 here
  if (package pkg2) {}
}

class C {
  <<__RequirePackage('pkg2')>>
  public function requiresPkg2(): void {
    // Error: methods honor __RequirePackage too
    if (package pkg2) {}
  }

  public function requiresNothing(): void {
    // OK: the attribute on the other method doesn't apply here
    if (package pkg2) {}
  }
}
