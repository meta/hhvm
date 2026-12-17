<?hh

interface I {
  function m():mixed;
}

class A implements I {
  final function m() :mixed{ }
}

class B extends A { }

abstract class C extends B implements I { }

class D extends C { }


<<__EntryPoint>>
function main_interface_final() :mixed{
$rc = new ReflectionClass(I::class);
var_dump($rc->getMethods()[0]->isFinal());

$rc = new ReflectionClass(A::class);
var_dump($rc->getMethods()[0]->isFinal());

$rc = new ReflectionClass(B::class);
var_dump($rc->getMethods()[0]->isFinal());

$rc = new ReflectionClass(C::class);
var_dump($rc->getMethods()[0]->isFinal());

$rc = new ReflectionClass(D::class);
var_dump($rc->getMethods()[0]->isFinal());
}
