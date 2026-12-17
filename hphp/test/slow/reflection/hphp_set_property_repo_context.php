<?hh

class SetPropertyRepoContextTarget {
  public int $p = 0;
}

// Asking for a context changes accessibility, even when no class has its name.
<<__EntryPoint>>
function hphp_set_property_repo_context_main(): void {
  hphp_set_property(
    new SetPropertyRepoContextTarget(),
    __hhvm_intrinsics\launder_value('NoSuchContextClass'),
    'p',
    1,
  );
  echo "not reached\n";
}
