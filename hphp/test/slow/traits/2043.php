<?hh

abstract class foo {
}

trait bar {

}

final class baz {

}
<<__EntryPoint>> function main(): void {
$x = new ReflectionClass(foo::class);
var_dump($x->isTrait());

$x = new ReflectionClass(bar::class);
var_dump($x->isTrait());

$x = new ReflectionClass(baz::class);
var_dump($x->isTrait());
}
