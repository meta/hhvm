<?hh

// Object and collection counts above INT_MAX are rejected like array sizes.
<<__EntryPoint>>
function main(): void {
  require __DIR__.'/unserialize-refs.inc';
  set_error_handler((int $_errno, string $_msg) ==> {
    ++DecodeWarnings::$count;
    return true;
  });
  $incomplete = 's:27:"__PHP_Incomplete_Class_Name";s:1:"X";';
  $inputs = dict[
    'object' => 'O:8:"stdClass":4294967297:{s:1:"a";i:1;}',
    'object INT_MAX + 1' => 'O:8:"stdClass":2147483648:{s:1:"a";i:1;}',
    'object negative' => 'O:8:"stdClass":-1:{}',
    'unknown class' => 'O:1:"X":4294967297:{'.$incomplete.
      's:1:"a";N;s:1:"b";N;s:1:"c";N;s:1:"d";N;s:1:"e";r:3;}',
    'Vector' => 'V:9:"HH\\Vector":4294967297:{i:1;}',
    'Map' => 'K:6:"HH\\Map":4294967297:{i:1;i:1;}',
    'Set' => 'V:6:"HH\\Set":4294967297:{i:1;}',
  ];
  foreach (vec[false, true] as $streaming) {
    foreach (vec[false, true] as $allow_classes) {
      echo 'streaming='.(int)$streaming.' classes='.(int)$allow_classes."\n";
      foreach ($inputs as $name => $input) {
        echo $name.': ';
        var_dump(decode($input, $streaming, $allow_classes) === false);
      }

      $result = decode(
        'v:2:{O:8:"stdClass":2:{s:1:"a";i:7;s:1:"b";i:8;}r:4;}',
        $streaming,
        $allow_classes,
      );
      echo 'valid count: ';
      var_dump($result[1] === 8);
    }
  }
}
