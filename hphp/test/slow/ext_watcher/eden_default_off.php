<?hh

<<__EntryPoint>>
async function main(): Awaitable<void> {
  var_dump(HH\watcher_eden_enabled());
  try {
    await HH\watcher_eden_get_clock('/unused');
    echo "unexpected success\n";
  } catch (InvalidOperationException $e) {
    echo $e->getMessage()."\n";
  }
}
