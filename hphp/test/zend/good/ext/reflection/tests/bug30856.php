<?hh
class bogus {
        const C = 'test';
        public static $a = bogus::C;
}
<<__EntryPoint>> function main(): void {
$class = new ReflectionClass(bogus::class);

var_dump($class->getStaticProperties());
echo "===DONE===\n";
}
