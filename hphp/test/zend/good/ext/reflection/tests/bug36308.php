<?hh
class Base {
    /** Base comment block */
    public $foo = 'bar';
}

class Extended extends Base {
    /** Extended commentary */
    public $foo = 'zim';
}
<<__EntryPoint>> function main(): void {
$reflect = new ReflectionClass(Extended::class);
$props = $reflect->getProperties();
echo $props[0]->getDocComment();
}
