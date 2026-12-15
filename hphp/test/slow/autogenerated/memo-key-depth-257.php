<?hh

<<__Memoize, __ALWAYS_INLINE>>
function memo_depth(vec<mixed> $v): int {
  return 7;
}

<<__EntryPoint>>
function main(): void {
  $v = vec[0];
  for ($i = 0; $i < 256; ++$i) {
    $v = vec[$v];
  }
  try {
    var_dump(memo_depth($v));
  } catch (InvalidArgumentException $e) {
    echo $e->getMessage(), "\n";
  }
}
