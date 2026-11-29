<?hh

<<__ALWAYS_INTERP, __NEVER_INLINE>>
function barrier(): void {}

<<__Memoize>>
async function memoized_value(): Awaitable<?vec<int>> {
  return __hhvm_intrinsics\launder_value(true)
    ? vec[__hhvm_intrinsics\launder_value(42)] : null;
}

<<__NEVER_INLINE>>
async function read_value(): Awaitable<int> {
  $v = await memoized_value();
  if ($v is nonnull) barrier();
  $out = $v is null ? -1 : $v[0];
  await memoized_value();
  return $out;
}

<<__EntryPoint>>
async function main(): Awaitable<void> {
  $ok = false;
  $request = apc_fetch('memo-async-nullable-type-request', inout $ok);
  $request = $ok ? (int)$request : 0;
  apc_store('memo-async-nullable-type-request', $request + 1);
  $out = 0;
  for ($i = 0; $i < 400; ++$i) {
    if ($request >= 2) barrier();
    $out = await read_value();
  }
  var_dump($out);
}
