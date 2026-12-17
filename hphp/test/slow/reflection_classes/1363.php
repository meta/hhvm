<?hh

function foo(Vector<int> $z): Vector<int> {
  return $z;
}
class C {
  function goo(): int {
    return 0;
  }
  function blah(): this {
    return $this;
  }
}
class C1 extends C {
  function goo() {
    return 0;
  }

  function foo() : arraykey {
    return $a;
  }
}
class C2 extends C1 {
  function goo(): string {
    return '0';
  }

  function foo() : string {
    return $a;
  }

  function bar<T as arraykey as int>() : T{
    return "foo";
  }
}
interface I {
  function m(): string;
  function n(): arraykey;
}
interface I1<T> {
  function m(): T;
}
trait T {
  function t(): C {
    return new C();
  }
}
class UseT {
  use T;
}

<<__EntryPoint>>
function main_1363() {
$rf = new ReflectionFunction('foo');
var_dump($rf->getReturnTypeText());
$rc = new ReflectionClass(C::class);
$rm = $rc->getMethod('goo');
var_dump($rm->getReturnTypeText());
$rm = $rc->getMethod('blah');
var_dump($rm->getReturnTypeText());
$rc = new ReflectionClass(C1::class);
$rm = $rc->getMethod('goo');
var_dump($rm->getReturnTypeText());
$rc = new ReflectionClass(C2::class);
$rm = $rc->getMethod('goo');
var_dump($rm->getReturnTypeText());
$rm = $rc->getMethod('foo');
var_dump($rm->getReturnTypeText());
$rm = $rc->getMethod('bar');
var_dump($rm->getReturnTypeText());
$rc = new ReflectionClass(I::class);
$rm = $rc->getMethod('m');
var_dump($rm->getReturnTypeText());
$rm = $rc->getMethod('n');
var_dump($rm->getReturnTypeText());
$rc = new ReflectionClass(I1::class);
$rm = $rc->getMethod('m');
var_dump($rm->getReturnTypeText());
$rc = new ReflectionClass(UseT::class);
$rm = $rc->getMethod('t');
var_dump($rm->getReturnTypeText());
}
