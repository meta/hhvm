<?hh

// Classes don't inherit an interface's statics, so `I::$x` (an LSB static at
// slot 0) isn't at slot 0, or anywhere, in the classes implementing `I`.
interface I {
  <<__LSB>> public static int $x = 1;
}

final class C1 implements I {
  public static int $y = 2;
}

final class C2 implements I {
  public static int $z = 3;
  public static int $x = 30;
}

function read(I $o): int {
  return $o::$x;
}

<<__EntryPoint>>
function main(): void {
  // The writes keep these statics out of persistent RDS in repo mode.
  I::$x = 7;
  C1::$y = 20;
  C2::$z = 33;
  C2::$x = 31;
  for ($i = 0; $i < 3; $i++) var_dump(read(new C2));
  var_dump(read(new C1));
}
