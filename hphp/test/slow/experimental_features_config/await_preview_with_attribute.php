<?hh

<<file:__EnableUnstableFeatures('allow_extended_await_syntax')>>

async function choose(bool $condition): Awaitable<int> {
  return $condition ? await async { return 42; } : 0;
}

<<__EntryPoint>>
async function main(): Awaitable<void> {
  var_dump(await choose(true), await choose(false));
}
