<?hh

class A {
	private $x;
}

class B extends A {
	private $x;
}

class C extends B {
	private $x;
}

class Test {
	private $x;
}

class Test2 extends Test {
	public $x;
}
<<__EntryPoint>>
function main_entry(): void {

  $rc = new ReflectionClass(C::class);
  var_dump($rc->getProperty('x')->getDeclaringClass()->getName());

  $rc = new ReflectionClass(B::class);
  var_dump($rc->getProperty('x')->getDeclaringClass()->getName());

  $rc = new ReflectionClass(A::class);
  var_dump($rc->getProperty('x')->getDeclaringClass()->getName());

  $rc = new ReflectionClass(Test2::class);
  var_dump($rc->getProperty('x')->getDeclaringClass()->getName());

  echo "Done\n";
}
