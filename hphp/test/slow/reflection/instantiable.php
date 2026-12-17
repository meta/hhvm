<?hh

class A {}
trait B {}
interface C {}
abstract class D {}
class E {
  protected function __construct()[] {}
}

<<__EntryPoint>>
function main_instantiable() :mixed{
var_dump((new ReflectionClass(A::class))->isInstantiable());
var_dump((new ReflectionClass(B::class))->isInstantiable());
var_dump((new ReflectionClass(C::class))->isInstantiable());
var_dump((new ReflectionClass(D::class))->isInstantiable());
var_dump((new ReflectionClass(E::class))->isInstantiable());
}
