<?hh

class Obj {
  public int $x = 1;
}

class A {
  <<__LSB>> public static readonly Obj $ro;
  <<__LSB>> public static vec<Obj> $objs = vec[];

  static function init(): void {
    static::$ro = new Obj();
  }
  static function mutate(): void {
    static::$ro->x = 2;
  }
  static function read(): void {
    $o = static::$ro;
  }
  static function append(readonly Obj $o): void {
    static::$objs[] = $o;
  }
}

class B extends A {}

<<__EntryPoint>>
function main(): void {
  B::init();
  try {
    B::mutate();
  } catch (ReadonlyViolationException $e) {
    echo $e->getMessage(), "\n";
  }
  try {
    B::read();
  } catch (ReadonlyViolationException $e) {
    echo $e->getMessage(), "\n";
  }
  try {
    B::append(new Obj());
  } catch (ReadonlyViolationException $e) {
    echo $e->getMessage(), "\n";
  }
}
