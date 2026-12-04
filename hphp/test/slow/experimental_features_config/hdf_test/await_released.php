<?hh

async function value(int $x): Awaitable<int> {
  await RescheduleWaitHandle::create(0, 0);
  return $x;
}

async function check(bool $condition): Awaitable<void> {
  var_dump($condition ? await value(10) : await value(20));
  concurrent {
    $x = $condition ? await value(30) : await value(40);
    $y = await value(await value(50));
  }
  var_dump($x, $y);
}

<<__EntryPoint>>
async function main(): Awaitable<void> {
  await check(true);
  await check(false);
}
