<?hh

<<__EntryPoint>>
function main(): void {
  require __DIR__.'/unserialize-refs.inc';
  set_error_handler((int $_errno, string $_msg) ==> {
    ++DecodeWarnings::$count;
    return true;
  });
  foreach (vec[false, true] as $streaming) {
    foreach (vec[false, true] as $allow_classes) {
      foreach (vec['r', 'R'] as $ref) {
        DecodeWarnings::$count = 0;
        echo 'streaming='.(int)$streaming.
          ' classes='.(int)$allow_classes.' ref='.$ref."\n";

        $result = decode(
          'v:3:{'.native_data('i:111;').native_data('i:222;').$ref.':3;}',
          $streaming,
          $allow_classes,
        );
        echo "native slot: ";
        var_dump($result[2] === 111);

        $result = decode(
          'v:3:{'.native_data('D:1:{s:1:"x";v:1:{i:123;}}').
          native_data('D:1:{s:1:"x";v:1:{i:456;}}').$ref.':4;}',
          $streaming,
          $allow_classes,
        );
        echo "native child: ";
        var_dump($result[2] === vec[123]);

        $result = decode(
          'v:2:{'.native_data('v:1:{'.native_data('v:1:{i:123;}').'}').
          $ref.':6;}',
          $streaming,
          $allow_classes,
        );
        echo "nested native child: ";
        var_dump($result[1] === 123);

        $native_key = 's:7:"'."\0native".'";';
        $result = decode(
          'v:3:{O:8:"stdClass":2:{'.$native_key.'v:1:{i:123;}'.
          $native_key.'i:456;}'.$ref.':3;'.$ref.':4;}',
          $streaming,
          $allow_classes,
        );
        echo "overwritten native data: ";
        var_dump($result[1] === 456 && $result[2] === 123);

        // The second Map reuses the stack frame that held the discarded value.
        $result = decode(
          'v:3:{K:6:"HH\\Map":2:{i:0;i:111;i:0;i:222;}'.
          'K:6:"HH\\Map":1:{i:9;i:333;}'.$ref.':6;}',
          $streaming,
          $allow_classes,
        );
        echo "duplicate Map slot: ";
        var_dump($result[0][0] === 111 && $result[2] === 222);

        $result = decode(
          'v:4:{K:9:"HH\\ImmMap":3:{s:1:"k";i:111;'.
          's:1:"k";v:1:{i:222;}s:1:"k";i:333;}'.
          $ref.':6;'.$ref.':7;'.$ref.':9;}',
          $streaming,
          $allow_classes,
        );
        echo "duplicate ImmMap children: ";
        var_dump(
          $result[0]['k'] === 111 && $result[1] === vec[222] &&
          $result[2] === 222 && $result[3] === 333,
        );

        echo "invalid reference: ";
        var_dump(decode(
          'v:2:{'.native_data('v:1:{i:123;}').$ref.':999;}',
          $streaming,
          $allow_classes,
        ) === false);
        echo "warnings: ";
        var_dump(DecodeWarnings::$count);

        $result = decode(
          'v:2:{'.native_data('D:1:{i:0;L:0:1:"x"{}}').$ref.':4;}',
          $streaming,
          $allow_classes,
        );
        echo "resource child: ";
        var_dump(is_resource($result[1]) && get_resource_type($result[1]) === 'x');
      }
    }

    // Adding more temporary values must not move the first one's slot.
    $values = '';
    for ($i = 0; $i < 1000; ++$i) {
      $values .= native_data('i:'.$i.';');
    }
    $result = decode('v:1001:{'.$values.'r:3;}', $streaming, false);
    echo "stable storage growth: ";
    var_dump($result[1000] === 0);
  }
}
