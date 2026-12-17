<?hh

class Test
{
    public $a = dict['a' => 1];
}
<<__EntryPoint>> function main(): void {
$ref = new ReflectionClass(Test::class);

print_r($ref->getDefaultProperties());
}
