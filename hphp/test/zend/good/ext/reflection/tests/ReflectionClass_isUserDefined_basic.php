<?hh
class C {
}
<<__EntryPoint>> function main(): void {
$r1 = new ReflectionClass(stdClass::class);
$r2 = new ReflectionClass(ReflectionClass::class);
$r3 = new ReflectionClass(ReflectionProperty::class);
$r4 = new ReflectionClass(Exception::class);
$r5 = new ReflectionClass(C::class);

var_dump($r1->isUserDefined(), $r2->isUserDefined(), $r3->isUserDefined(),
         $r4->isUserDefined(), $r5->isUserDefined());
}
