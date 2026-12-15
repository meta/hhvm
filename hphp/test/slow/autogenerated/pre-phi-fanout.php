<?hh

final class Box {
  public function __construct(public string $s) {}
}

<<__NEVER_INLINE>>
function keep(mixed $_): void {}

<<__NEVER_INLINE>>
function fanout(bool $c, int $n, Box $u, Box $v): vec<Box> {
  $s = new Box(str_repeat('B', $n));
  $a = $s;
  $d0 = $s;
  $d1 = $s;
  for ($i = 0; $i < $n; ++$i) {}
  if ($c) {
    $a = $u;
  } else {
    $d0 = $u;
    $d1 = $v;
  }
  $res = vec[$d0, $d1];
  keep($s->s);
  return $res;
}

<<__EntryPoint>>
function main(): void {
  $u = new Box('u');
  $v = new Box('v');
  for ($i = 0; $i < 6; ++$i) {
    $p = fanout(($i % 2) === 0, 2, $u, $v);
    $x = $p[1];
    $p = vec[];
    echo $x->s, "\n";
  }
}
