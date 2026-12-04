<?hh

class ReifiedBox<reify T> {}

function reified_box(string $types): string {
  return 'O:10:"ReifiedBox":1:{s:14:"86reified_prop";'.$types.'}';
}

function reject_metadata_ref(
  string $object,
  int $id,
  string $ref,
  bool $streaming,
): void {
  var_dump(decode('v:2:{'.$object.$ref.':'.$id.';}', $streaming, true) === false);
}

<<__EntryPoint>>
function test_reified_refs(): void {
  require __DIR__.'/unserialize-refs.inc';
  set_error_handler((int $_errno, string $_msg) ==> {
    ++DecodeWarnings::$count;
    return true;
  });
  foreach (vec[false, true] as $streaming) {
    foreach (vec['r', 'R'] as $ref) {
      DecodeWarnings::$count = 0;
      echo 'streaming='.(int)$streaming.' ref='.$ref."\n";
      $int_type = 'D:1:{s:4:"kind";i:1;}';
      $first = reified_box('v:1:{'.$int_type.'}');
      echo "reified slot: ";
      reject_metadata_ref($first, 3, $ref, $streaming);

      $first = reified_box('D:1:{i:0;'.$int_type.'}');
      echo "coerced root: ";
      reject_metadata_ref($first, 3, $ref, $streaming);
      echo "coerced child: ";
      reject_metadata_ref($first, 4, $ref, $streaming);

      $tuple = 'D:2:{s:4:"kind";i:10;s:10:"elem_types";'.
        'D:1:{i:0;'.$int_type.'}}';
      $first = reified_box('v:1:{'.$tuple.'}');
      echo "coerced nested list: ";
      reject_metadata_ref($first, 6, $ref, $streaming);
      echo "coerced nested child: ";
      reject_metadata_ref($first, 7, $ref, $streaming);

      $shared_tuple = 'D:2:{s:4:"kind";i:10;s:10:"elem_types";'.
        'v:2:{'.$tuple.$ref.':6;}}';
      echo "reference inside metadata: ";
      var_dump(decode(
        reified_box('v:1:{'.$shared_tuple.'}'), $streaming, true,
      ) === false);

      echo "reference to earlier array: ";
      var_dump(decode(
        'v:2:{v:1:{'.$int_type.'}'.reified_box($ref.':2;').'}',
        $streaming,
        true,
      ) === false);

      echo "invalid metadata type: ";
      var_dump(decode(reified_box('i:123;'), $streaming, true) === false);
      echo "warnings: ";
      var_dump(DecodeWarnings::$count);
    }
    $result = decode(serialize(new ReifiedBox<(int, string)>()), $streaming, true);
    echo "valid round trip: ";
    var_dump($result is ReifiedBox<(int, string)>);
  }
}
