<?hh

// Only the internal serializer writes the 'T' tag, so unserialize() must not
// accept it.
<<__EntryPoint>>
function main(): void {
  require __DIR__.'/unserialize-refs.inc';
  set_error_handler((int $_errno, string $_msg) ==> {
    ++DecodeWarnings::$count;
    return true;
  });
  $inputs = dict[
    'type structure' => 'T:1:{s:4:"kind";i:1;}',
    'unknown kind' => 'T:1:{s:4:"kind";i:99;}',
    'mistyped field' => 'T:2:{s:4:"kind";i:1;s:5:"alias";i:1;}',
    'nested' => 'v:2:{T:2:{s:4:"kind";i:1;s:1:"x";v:1:{i:123;}}r:5;}',
  ];
  foreach (vec[false, true] as $streaming) {
    foreach (vec[false, true] as $allow_classes) {
      echo 'streaming='.(int)$streaming.' classes='.(int)$allow_classes."\n";
      foreach ($inputs as $name => $input) {
        echo $name.': ';
        var_dump(decode($input, $streaming, $allow_classes) === false);
      }
    }
  }
}
