<?hh

<<file:__EnableUnstableFeatures(
  'allow_extended_await_syntax',
  'allow_conditional_await_syntax',
)>>

class Calls {
  public static int $count = 0;
}

async function n(int $x, bool $suspend): Awaitable<int> {
  ++Calls::$count;
  if ($suspend) {
    await RescheduleWaitHandle::create(0, 0);
  }
  return $x;
}

class Box {
  public dict<int, dict<int, int>> $d = dict[0 => dict[]];
}

function unexpected(): int {
  throw new Exception('Unexpected branch evaluation');
}

function check(string $name, bool $result): void {
  echo $name.': ';
  var_dump($result);
}

async function test(bool $suspend): Awaitable<void> {
  echo $suspend ? "suspending\n" : "eager\n";

  Calls::$count = 0;
  $d = dict[0 => dict[]];
  $d[await n(await n(0, $suspend), $suspend)][await n(1, $suspend)] = 42;
  check('assign', $d === dict[0 => dict[1 => 42]]);
  check('key calls', Calls::$count === 3);

  $d = dict[0 => dict[]];
  $d[await n(await n(0, $suspend), $suspend)]
    [await n(await n(1, $suspend), $suspend)] = 42;
  check('both nested', $d === dict[0 => dict[1 => 42]]);

  $d = dict[0 => dict[]];
  $d[await n(0, $suspend)][await n(await n(1, $suspend), $suspend)] = 42;
  check('outer nested', $d === dict[0 => dict[1 => 42]]);

  $d = dict[0 => dict[]];
  $d[await n(0, $suspend) ? unexpected() : await n(0, $suspend)]
    [await n(1, $suspend)] = 42;
  check('conditional key', $d === dict[0 => dict[1 => 42]]);

  $d = dict[0 => dict[]];
  $d[await n(0, $suspend) |> await n($$, $suspend)]
    [await n(1, $suspend)] = 42;
  check('pipe key', $d === dict[0 => dict[1 => 42]]);

  $d = dict[0 => dict[1 => dict[]]];
  $d[await n(await n(0, $suspend), $suspend)]
    [await n(1, $suspend)][await n(2, $suspend)] = 42;
  check('three keys', $d === dict[0 => dict[1 => dict[2 => 42]]]);

  $d = dict[0 => dict[1 => vec[]]];
  $d[await n(await n(0, $suspend), $suspend)][await n(1, $suspend)][] = 42;
  check('append', $d === dict[0 => dict[1 => vec[42]]]);

  $d = dict[0 => dict[1 => 40]];
  $d[await n(await n(0, $suspend), $suspend)][await n(1, $suspend)] += 2;
  check('compound', $d === dict[0 => dict[1 => 42]]);

  $d = dict[0 => dict[1 => null]];
  $d[await n(await n(0, $suspend), $suspend)][await n(1, $suspend)] ??= 42;
  check('coalesce null', $d === dict[0 => dict[1 => 42]]);
  $d = dict[0 => dict[1 => 42]];
  $d[await n(await n(0, $suspend), $suspend)]
    [await n(1, $suspend)] ??= unexpected();
  check('coalesce set', $d === dict[0 => dict[1 => 42]]);

  $box = new Box();
  $box->d[await n(await n(0, $suspend), $suspend)]
    [await n(1, $suspend)] = 42;
  check('property base', $box->d === dict[0 => dict[1 => 42]]);

  $d = dict[0 => dict[]];
  list($d[await n(await n(0, $suspend), $suspend)]
    [await n(1, $suspend)], $other) = vec[42, 43];
  check('list', $d === dict[0 => dict[1 => 42]] && $other === 43);

  $d = dict[0 => dict[]];
  $d[await n(await n(0, $suspend), $suspend)][await n(1, $suspend)] =
    await n(42, $suspend);
  check('awaited rhs', $d === dict[0 => dict[1 => 42]]);

  $d = dict[0 => dict[]];
  $d[0][1] = await n(42, $suspend);
  check('rhs only', $d === dict[0 => dict[1 => 42]]);
}

<<__EntryPoint>>
async function main(): Awaitable<void> {
  await test(false);
  await test(true);
}
