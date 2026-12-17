<?hh

interface TestInterface {}
class TestClass {}
interface DerivedInterface extends TestInterface {}
<<__EntryPoint>> function main(): void {
$reflectionClass = new ReflectionClass(TestInterface::class);
$reflectionClass2 = new ReflectionClass(TestClass::class);
$reflectionClass3 = new ReflectionClass(DerivedInterface::class);

var_dump($reflectionClass->isInterface());
var_dump($reflectionClass2->isInterface());
var_dump($reflectionClass3->isInterface());
}
