<?hh

// LSB statics reached through static:: from a trait and from an abstract
// class, with a private non-LSB static declared before each of them.
trait T {
  private static int $tp = 0;
  <<__LSB>> public static int $tx = 1;

  public static function bumpT(): int {
    static::$tx += 10;
    return static::$tx;
  }
}

class A {
  use T;
}

final class B extends A {}

abstract class Base {
  private static int $bp = 0;
  <<__LSB>> public static int $bx = 100;

  public static function bumpBase(): int {
    static::$bx += 1;
    return static::$bx;
  }
}

final class D extends Base {}

<<__EntryPoint>>
function main(): void {
  for ($i = 0; $i < 2; $i++) {
    var_dump(A::bumpT(), B::bumpT(), T::bumpT());
    var_dump(Base::bumpBase(), D::bumpBase());
  }
  var_dump(A::$tx, B::$tx, T::$tx, Base::$bx, D::$bx);
}
