<?hh
<<file:__EnableUnstableFeatures('allow_conditional_await_syntax')>>

function bump(inout int $x): int {
  ++$x;
  return $x;
}

async function if_bodies(Awaitable<bool> $ready, int $x): Awaitable<void> {
  if (await $ready) {
    $_ = bump(inout $x) + 1;
  } else {
    $_ = bump(inout $x) + 2;
  }
  if (await $ready) {
    if ($x > 0) {
      $_ = bump(inout $x) + 3;
    }
  }
  if (await $ready)
    $_ = bump(inout $x) + 4;
}

async function for_clauses(Awaitable<bool> $ready, int $x): Awaitable<void> {
  for ($run = await $ready; $run; $run = false) {
    $_ = bump(inout $x) + 1;
  }
  for ($run = await $ready; bump(inout $x) > 0; $_ = bump(inout $x) + 1) {
    break;
  }
  for ($_ = bump(inout $x) + 1; await $ready; $_ = bump(inout $x) + 1) {
    break;
  }
  for ($_ = bump(inout $x) + 1; false; $run = await $ready) {}
  for ($x = bump(inout $x), $run = await $ready; false;) {}
}

async function other_bodies(
  Awaitable<int> $number,
  Awaitable<vec<int>> $items,
  int $x,
): Awaitable<void> {
  switch (await $number) {
    case 0:
      $_ = bump(inout $x) + 1;
      break;
    default:
      $_ = bump(inout $x) + 2;
  }
  foreach (await $items as $item) {
    $_ = bump(inout $x) + $item;
  }
}

function consume(inout int $x, int $value): int {
  $x += $value;
  return $x;
}

async function final_inout(Awaitable<int> $number, int $x): Awaitable<void> {
  $x = consume(inout $x, await $number);
  consume(inout $x, await $number);
  for ($x = consume(inout $x, await $number); false;) {}
  for (; false; $x = consume(inout $x, await $number)) {}
  concurrent {
    $x = consume(inout $x, await $number);
  }
}
