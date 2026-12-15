<?hh

<<__EntryPoint>>
async function main(): Awaitable<void> {
  var_dump(HH\watcher_eden_enabled());
  try {
    await HH\watcher_eden_changes_since('/unused', 'since:c:1:1:1:1');
    echo "unexpected success\n";
  } catch (InvalidOperationException $e) {
    echo $e->getMessage()."\n";
  }
}
