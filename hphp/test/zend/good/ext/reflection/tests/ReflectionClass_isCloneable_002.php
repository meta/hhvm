<?hh

trait foo {
}

abstract class bar {
}

interface baz {
}

<<__EntryPoint>>
function main_entry(): void {
  $obj = new ReflectionClass(foo::class);
  var_dump($obj->isCloneable());
  $obj = new ReflectionClass(bar::class);
  var_dump($obj->isCloneable());
  $obj = new ReflectionClass(baz::class);
  var_dump($obj->isCloneable());
}
