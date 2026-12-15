<?hh

abstract class Base {
  // Subclasses don't inherit these, so they keep $counter at a lower slot.
  private static int $hidden1 = 1;
  private static int $hidden2 = 2;
  <<__LSB>> protected static int $counter = 0;

  static function bump(): int {
    static::$counter++;
    return static::$counter;
  }
}

class Mid extends Base {}
class Leaf extends Mid {}

<<__EntryPoint>>
function main(): void {
  for ($i = 0; $i < 10; $i++) Mid::bump();
  for ($i = 0; $i < 20; $i++) Leaf::bump();
  // Base itself keeps $counter at the slot it declares it at.
  for ($i = 0; $i < 30; $i++) Base::bump();
  var_dump(Mid::bump(), Leaf::bump(), Base::bump());
}
