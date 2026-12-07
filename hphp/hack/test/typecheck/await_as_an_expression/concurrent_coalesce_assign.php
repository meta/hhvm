<?hh

async function value(): Awaitable<int> {
  return 1;
}

async function test(?int $x, ?int $fallback): Awaitable<void> {
  concurrent {
    $x ??= await value();
    $y = $fallback ?? await value();
    $z = await async {
      $local = $fallback;
      $local ??= await value();
      return $local;
    };
  }
  $x ??= await value();
}
