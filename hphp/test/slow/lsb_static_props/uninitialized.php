<?hh

class Base {
  <<__LSB>> protected static int $n = 10;
  <<__LSB, __LateInit>> protected static int $late;

  static function inc(): int {
    $n = static::$n + 1;
    static::$n = $n;
    return $n;
  }
  static function setLate(int $v): void {
    static::$late = $v;
  }
  static function getLate(): int {
    return static::$late;
  }
  static function hasLate(): bool {
    return isset(static::$late);
  }
}

class C0 extends Base {}
class C1 extends Base {}
class C2 extends C1 {}

<<__EntryPoint>>
function main(): void {
  // Warm up on one class, then touch the others' statics for the first time
  // from the warm code.
  for ($i = 0; $i < 50; $i++) C0::inc();
  foreach (vec[C1::class, C2::class, C0::class] as $cls) {
    var_dump($cls::inc());
  }

  var_dump(C1::hasLate());
  try {
    C1::getLate();
  } catch (InvalidOperationException $e) {
    echo $e->getMessage(), "\n";
  }
  C1::setLate(7);
  var_dump(C1::hasLate(), C1::getLate(), C2::hasLate());
}
