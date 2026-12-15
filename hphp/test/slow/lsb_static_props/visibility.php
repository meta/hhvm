<?hh

class A {
  <<__LSB>> public static int $pub = 0;
  <<__LSB>> private static int $priv = 0;
}

class B extends A {
  static function readPriv(): int {
    return static::$priv;
  }
}

<<__EntryPoint>>
function main(): void {
  // Initialize B's statics first, so the access doesn't take the slow path
  // for that reason alone.
  B::$pub++;
  B::readPriv();
}
