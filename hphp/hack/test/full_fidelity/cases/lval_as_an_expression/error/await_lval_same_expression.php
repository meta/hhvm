<?hh
<<file:__EnableUnstableFeatures('allow_conditional_await_syntax')>>

function bump(inout int $x): int {
  ++$x;
  return $x;
}

async function same_expression(
  Awaitable<bool> $ready,
  Awaitable<int> $number,
  int $x,
): Awaitable<int> {
  if ((await $ready) && bump(inout $x) > 0) {}
  for ($i = (await $number) + bump(inout $x); false;) {}
  for (await $number, bump(inout $x) + 1; false;) {}
  for (; (await $ready) && bump(inout $x) > 0;) {}
  for (; false; $i = (await $number) + bump(inout $x)) {}
  for (; false; await $number, bump(inout $x) + 1) {}
  switch ((await $number) + bump(inout $x)) {
    default:
      break;
  }
  foreach (vec[await $number, bump(inout $x)] as $item) {}
  $_ = (await $number) + bump(inout $x);
  $_ = bump(inout $x) + (await $number);
  concurrent {
    $_ = (await $number) + bump(inout $x);
  }
  return (await $number) + bump(inout $x);
}
