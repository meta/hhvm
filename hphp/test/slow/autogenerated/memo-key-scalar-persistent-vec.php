<?hh

<<__Memoize, __ALWAYS_INLINE>>
function f(vec<mixed> $v): int {
  return 7;
}

<<__NEVER_INLINE>>
function g(bool $w): bool {
  $v = $w ? vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[0]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]] : vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]];
  try {
    f($v);
    return false;
  } catch (InvalidArgumentException $_) {
    return true;
  }
}

<<__EntryPoint, __ALWAYS_INTERP, __NEVER_INLINE>>
function main(): void {
  f(vec[0]);
  var_dump(g(true) && g(false));
}
