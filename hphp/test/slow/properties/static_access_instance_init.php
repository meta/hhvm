<?hh

// Reading a static property initializes the class's static properties but
// not its instance properties, whether or not the class is known.
class Base {
  public int $value = MissingClass::VALUE;
  public static int $direct = 0;
  <<__LSB>> public static int $counter = 0;

  <<__NEVER_INLINE>>
  public static function readDirect(): int {
    return Base::$direct;
  }

  <<__NEVER_INLINE>>
  public static function readCounter(): int {
    return static::$counter;
  }
}

class Child extends Base {
  public int $value = 1;
}

<<__EntryPoint>>
function main(): void {
  for ($i = 0; $i < 100; ++$i) Child::readCounter();
  var_dump(Base::readDirect());
  var_dump(Base::readCounter());
  var_dump((new Child())->value);
  new Base();
}
