<?hh

<<file:__PackageOverride('entrypoint')>>

<<__EntryPoint>>
function implicit_selection_whole_family_main(): void {
  foreach (vec['a', 'b', 'core'] as $member) {
    echo $member, ': ',
      function_exists('implicit_selection_'.$member)
        ? "present\n"
        : "missing\n";
  }
}
