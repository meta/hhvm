<?hh
class Foo {
    const c1 = 1;
}
<<__EntryPoint>> function main(): void {
$class = new ReflectionClass(Foo::class);
var_dump($class->getConstant("c1"));
var_dump($class->getConstant("c2"));
}
