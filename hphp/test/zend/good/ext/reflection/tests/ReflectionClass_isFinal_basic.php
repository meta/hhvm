<?hh

class TestClass {}
final class TestFinalClass {}
<<__EntryPoint>> function main(): void {
$normalClass = new ReflectionClass(TestClass::class);
$finalClass = new ReflectionClass(TestFinalClass::class);

var_dump($normalClass->isFinal());
var_dump($finalClass->isFinal());
}
