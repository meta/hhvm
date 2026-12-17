<?hh
class MyObject { }
<<__EntryPoint>> function main(): void {
$objectClass= new ReflectionClass(MyObject::class);
var_dump($objectClass->isSubclassOf($objectClass));
}
