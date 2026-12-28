<?hh

// A SQLite3 owns its sqlite3 handle, which cannot be copied: a copy would leave
// two objects each closing the same handle.

<<__EntryPoint>>
function main_sqlite3_clone_refused(): void {
  $db = new SQLite3(':memory:');
  $db->exec('CREATE TABLE t (v INT)');
  echo "opened\n";

  // Refused, and the message names the reason.
  $copy = clone $db;
  echo "unreachable\n";
}
