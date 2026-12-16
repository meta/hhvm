<?hh
<<file: __EnableUnstableFeatures('named_parameters')>>

<<__NEVER_INLINE>>
function profile_variadic(
  int $first,
  named string $label = 'default',
  mixed ...$rest
): void {}

function profile_args(
  string $event,
  string $name,
  dict<string, mixed> $info,
): void {
  if ($event === 'enter') {
    var_dump($info['args']);
  }
}

<<__EntryPoint>>
function main(): void {
  fb_setprofile(
    profile_args<>,
    SETPROFILE_FLAGS_DEFAULT,
    vec['profile_variadic'],
  );
  profile_variadic(10);
  profile_variadic(20, 30, 40, label='ignored');
  fb_setprofile(null);
}
