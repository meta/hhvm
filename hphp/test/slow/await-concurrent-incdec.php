<?hh

<<file:__EnableUnstableFeatures(
  'allow_extended_await_syntax',
  'allow_conditional_await_syntax',
)>>

async function n(int $x, bool $suspend): Awaitable<int> {
  if ($suspend) {
    await RescheduleWaitHandle::create(0, 0);
  }
  return $x;
}

function check(string $name, bool $result): void {
  echo $name.': ';
  var_dump($result);
}

async function test(bool $suspend): Awaitable<void> {
  echo $suspend ? "suspending\n" : "eager\n";

  $v = vec[10];
  concurrent {
    ++$v[await n(await n(0, $suspend), $suspend)];
    await n(1, $suspend);
  }
  check('prefix increment', $v === vec[11]);

  $v = vec[10];
  concurrent {
    --$v[await n(await n(0, $suspend), $suspend)];
    await n(1, $suspend);
  }
  check('prefix decrement', $v === vec[9]);

  $v = vec[10];
  concurrent {
    $v[await n(await n(0, $suspend), $suspend)]++;
    await n(1, $suspend);
  }
  check('postfix increment', $v === vec[11]);

  $v = vec[10];
  concurrent {
    $v[await n(await n(0, $suspend), $suspend)]--;
    await n(1, $suspend);
  }
  check('postfix decrement', $v === vec[9]);

  $d = dict[0 => vec[10]];
  concurrent {
    ++$d[await n(await n(0, $suspend), $suspend)][await n(0, $suspend)];
    await n(1, $suspend);
  }
  check('nested member', $d === dict[0 => vec[11]]);

  $v = vec[10];
  concurrent {
    ++$v[await n(0, $suspend) ? 1 : await n(0, $suspend)];
    await n(1, $suspend);
  }
  check('conditional key', $v === vec[11]);

  $v = vec[10];
  concurrent {
    ++$v[await n(0, $suspend) |> await n($$, $suspend)];
    await n(1, $suspend);
  }
  check('pipe key', $v === vec[11]);

  $v = vec[10];
  concurrent {
    ++$v[await n(await n(0, $suspend), $suspend)];
    await n(await n(1, $suspend), $suspend);
  }
  check('sequential sibling', $v === vec[11]);

  $v = vec[10];
  concurrent {
    ++$v[await n(0, $suspend)];
    await n(1, $suspend);
  }
  check('simple await', $v === vec[11]);

  $v = vec[10];
  concurrent {
    $v[await n(await n(0, $suspend), $suspend)] += 1;
    await n(1, $suspend);
  }
  check('compound control', $v === vec[11]);
}

<<__EntryPoint>>
async function main(): Awaitable<void> {
  await test(false);
  await test(true);
}
