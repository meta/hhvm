<?hh

trait B {
  public function __construct() {
    var_dump('__construct');
  }
}
class A {
  use B;
}

function main() :mixed{
  foreach (vec['A', 'B'] as $class) {
    $rc = new ReflectionClass(HH\classname_to_class($class));
    foreach ($rc->getMethods() as $method) {
      var_dump($method->isConstructor());
    }
  }

  new A;
  $rc = new ReflectionClass(A::class);
  var_dump($rc->newInstance());
  var_dump($rc->newInstanceWithoutConstructor());
}

<<__EntryPoint>>
function main_constructor_reflection1() :mixed{
main();
}
