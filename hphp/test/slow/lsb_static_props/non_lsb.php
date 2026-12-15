<?hh

class A {
  // Not LSB: subclasses don't inherit it.
  private static int $priv = 1;
  <<__LSB>> public static int $lsb = 2;

  static function readPriv(): int {
    return static::$priv;
  }
}

class B extends A {}

<<__EntryPoint>>
function main(): void {
  var_dump(A::readPriv());
  // Initialize B's statics first, so the access doesn't take the slow path
  // for that reason alone.
  B::$lsb++;
  var_dump(B::readPriv());
}
