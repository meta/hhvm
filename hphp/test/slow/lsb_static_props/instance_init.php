<?hh

// Reading an LSB static initializes the class's statics but not its instance
// properties, including when a subclass already initialized those statics.
class Base {
  public int $value = MissingClass::VALUE;
  <<__LSB>> public static int $counter = 0;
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
  echo "child initialized\n";
  try {
    var_dump(Base::readCounter());
  } catch (Throwable $e) {
    echo $e->getMessage(), "\n";
  }
}
