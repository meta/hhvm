<?hh
<<file: __PackageOverride('explicit')>>

function implicit_deployment_print_exists(string $name): void {
  $exists = HH\implicit_package_family_exists($name) ? 'true' : 'false';
  echo $name.'='.$exists."\n";
}

// The zeta template does not list zeta itself; the family exists because the
// active deployment is named after it.
<<__EntryPoint>>
function implicit_deployment_main(): void {
  foreach (vec['zeta', 'alpha', 'soft'] as $name) {
    implicit_deployment_print_exists($name);
  }
  var_dump(HH\package_exists('explicit'));
}
