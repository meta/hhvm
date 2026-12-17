<?hh

<<__EntryPoint>>
function main() :mixed{
    var_dump((new ReflectionClass(A::class))->isAbstract());
}
