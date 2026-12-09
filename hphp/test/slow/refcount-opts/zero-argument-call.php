<?hh

final class Holder {
  public static mixed $value = null;
}

<<__NEVER_INLINE>>
function clear_value(): bool {
  Holder::$value = null;
  return true;
}

<<__NEVER_INLINE>>
function retain_value(): dict<string, int> {
  $value = Holder::$value;
  // The local must keep its reference when clear_value() releases the static.
  if (!clear_value()) return dict[];
  return $value is dict<_, _> ? $value : dict[];
}

<<__EntryPoint>>
function main(): void {
  $ok = true;
  for ($i = 0; $i < 3000; ++$i) {
    Holder::$value = ($i & 1) === 0 ? dict['n' => $i] : null;
    $result = retain_value();
    $expected = ($i & 1) === 0 ? dict['n' => $i] : dict[];
    $ok = $ok && $result === $expected;
  }
  var_dump($ok);
}
