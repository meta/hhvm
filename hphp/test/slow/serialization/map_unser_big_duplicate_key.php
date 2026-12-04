<?hh

// A repeated key makes the big-Map fast path fall back to the normal path,
// which keeps the first value of each key. The fast path must leave nothing
// behind in the Map when it gives up. Runs with
// -vServer.UnserializationBigMapThreshold=1, so small Maps take the fast path
// too.

function decode_map(string $input): Map<string, mixed> {
  return unserialize($input, dict['allowed_classes' => false]) as Map<_, _>;
}

function show(Map<string, mixed> $m): string {
  $parts = vec[];
  foreach ($m as $k => $v) {
    $parts[] = $k.'='.(string)$v;
  }
  return $m->count().' ['.implode(' ', $parts).']';
}

// Look up, add and remove keys: a hash entry left behind breaks these.
function exercise(Map<string, mixed> $m): void {
  foreach ($m->keys() as $k) {
    invariant($m->containsKey($k), 'listed key must be found');
  }
  $count = $m->count();
  for ($i = 0; $i < 100; $i++) {
    $m['added'.$i] = $i;
  }
  for ($i = 0; $i < 100; $i++) {
    invariant($m['added'.$i] === $i, 'added key must keep its value');
    $m->remove('added'.$i);
  }
  invariant($m->count() === $count, 'count must be back to what it was');
}

<<__EntryPoint>>
function main(): void {
  $small = dict[
    'no repeat' => 'K:6:"HH\\Map":2:{s:1:"a";i:1;s:1:"b";i:2;}',
    'last repeats first' =>
      'K:6:"HH\\Map":3:{s:1:"a";i:1;s:1:"b";i:2;s:1:"a";i:3;}',
    'adjacent' => 'K:6:"HH\\Map":2:{s:1:"a";i:1;s:1:"a";i:2;}',
    'all the same' =>
      'K:6:"HH\\Map":4:{s:1:"a";i:1;s:1:"a";i:2;s:1:"a";i:3;s:1:"a";i:4;}',
    'string values' =>
      'K:6:"HH\\Map":3:{s:1:"a";s:1:"x";s:1:"b";s:1:"y";s:1:"b";s:1:"z";}',
  ];
  foreach ($small as $name => $input) {
    $m = decode_map($input);
    echo $name.': '.show($m)."\n";
    exercise($m);
    $m->remove('a');
    echo $name.', a removed: '.show($m)."\n";
  }

  // 65536 entries: two other keys, then "x" 65534 times.
  $t = str_repeat('T', 32);
  $m = decode_map(
    'K:6:"HH\\Map":65536:{s:16:"'.str_repeat('U', 16).'";i:0;'.
    's:32:"'.$t.'";i:4096;s:1:"x";s:32:"'.$t.'";'.
    str_repeat('s:1:"x";i:0;', 65533).'}',
  );
  echo 'many repeats: '.show($m)."\n";
  exercise($m);
  $m->remove(str_repeat('T', 32));
  echo 'many repeats, T removed: '.show($m)."\n";

  // 65538 entries: the last key repeats the first.
  $entries = vec[];
  for ($i = 0; $i < 65537; $i++) {
    $entries[] = sprintf('s:8:"k%07d";i:%d;', $i, $i);
  }
  $m = decode_map(
    'K:6:"HH\\Map":65538:{'.implode('', $entries).'s:8:"k0000000";i:-1;}',
  );
  $sum = 0;
  foreach ($m as $v) {
    $sum += (int)$v;
  }
  echo 'last of 65538 repeats first: count='.$m->count().
    ' first='.(string)$m['k0000000'].' sum='.$sum."\n";
  exercise($m);
  echo "done\n";
}
