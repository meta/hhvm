<?hh

class A {
  <<__DynamicallyCallable>> public static function foo() :mixed{
    var_dump(static::class);
  }
  public static function bar() :mixed{
    $x = new B;
    $x->fiz(self::foo());
  }
  function fiz($x) :mixed{
}
}
class B extends A {
}

<<__EntryPoint>>
function main_1885() :mixed{
$array = vec['foo'];
array_map('B::foo', $array);
B::foo();
A::bar();
}
