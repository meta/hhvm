<?hh

class Foobar {}
class FoobarGenerics<T1, T2>{}
class FoobarReified<reify T1, T2, <<__Warn, __Soft>> reify T3> {}

<<__EntryPoint>>
function main(): void {
  var_dump((new ReflectionClass(Foobar::class))->getReifiedTypeParamInfo());
  var_dump(
    (new ReflectionClass(FoobarGenerics::class))->getReifiedTypeParamInfo()
  );
  var_dump(
    (new ReflectionClass(FoobarReified::class))->getReifiedTypeParamInfo()
  );
}
