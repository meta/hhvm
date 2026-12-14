<?hh

function bump(inout int $x): int {
  ++$x;
  return $x;
}

async function later<T>(T $value): Awaitable<T> {
  await RescheduleWaitHandle::create(0, 0);
  return $value;
}

async function check(bool $ready): Awaitable<void> {
  $x = 0;
  if (await later($ready)) {
    $result = bump(inout $x) + 10;
  } else {
    $result = bump(inout $x) + 20;
  }
  invariant($x === 1, 'if body must copy out once');
  invariant($result === ($ready ? 11 : 21), 'wrong branch or return value');

  if (await later(true)) {
    if ($ready) {
      $result = bump(inout $x) + 30;
    } else {
      $result = bump(inout $x) + 40;
    }
  }
  invariant($x === 2, 'nested body must copy out once');
  invariant($result === ($ready ? 32 : 42), 'wrong nested result');

  for ($run = await later(true); $run; $run = false) {
    $result = bump(inout $x) + 50;
  }
  invariant($x === 3 && $result === 53, 'wrong for result');

  switch (await later($ready)) {
    case true:
      $result = bump(inout $x) + 60;
      break;
    default:
      $result = bump(inout $x) + 70;
  }
  invariant($x === 4, 'switch body must copy out once');
  invariant($result === ($ready ? 64 : 74), 'wrong switch result');

  foreach (await later(vec[80, 90]) as $offset) {
    $result = bump(inout $x) + $offset;
  }
  invariant($x === 6 && $result === 96, 'wrong foreach result');
}

<<__EntryPoint>>
function main(): void {
  HH\Asio\join(check(true));
  HH\Asio\join(check(false));
  echo "OK\n";
}
