<?hh

class Foo {
}
interface Ioo {
}

<<__EntryPoint>>
function main_1358() :mixed{
$c = new ReflectionClass(Foo::class);
$i = new ReflectionClass(Ioo::class);
var_dump($c->getFileName() !== '');
var_dump($i->getFileName() !== '');
}
