<?hh

<<__Memoize, __ALWAYS_INLINE>>
function f(vec<mixed> $v): int {
  return 7;
}

<<__EntryPoint>>
function main(): void {
  try {
    var_dump(f(vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[vec[0]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]));
  } catch (InvalidArgumentException $e) {
    echo $e->getMessage(), "\n";
  }
}
