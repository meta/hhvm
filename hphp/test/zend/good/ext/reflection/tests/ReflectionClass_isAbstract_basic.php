<?hh

class TestClass {}
abstract class TestAbstractClass {}
<<__EntryPoint>> function main(): void {
$testClass = new ReflectionClass(TestClass::class);
$abstractClass = new ReflectionClass(TestAbstractClass::class);

var_dump($testClass->isAbstract());
var_dump($abstractClass->isAbstract());
}
