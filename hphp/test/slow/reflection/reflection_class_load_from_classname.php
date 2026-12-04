<?hh
<<file:__EnableUnstableFeatures('class_type')>>

interface I {}
trait T {}
enum E: int {
  ONE = 1;
}
<<__DynamicallyReferenced>>
class C implements I {
  use T;
}

function show(ReflectionClass $rc): void {
  echo $rc->getName();
  if ($rc->isInterface()) echo " (interface)";
  if ($rc->isTrait()) echo " (trait)";
  if ($rc->isEnum()) echo " (enum)";
  echo "\n";
}

<<__EntryPoint>>
function main_reflection_class_load_from_classname(): void {
  set_error_handler((int $_errno, string $msg) ==> {
    echo "NOTICE: ".$msg."\n";
    return true;
  });

  show(ReflectionClass::loadFromClassname(C::class));
  show(ReflectionClass::loadFromClassname(HH\classname_to_class(nameof C)));
  show(ReflectionClass::loadFromClassname('C'));
  show(ReflectionClass::loadFromClassname('c'));
  show(ReflectionClass::loadFromClassname('I'));
  show(ReflectionClass::loadFromClassname('T'));
  show(ReflectionClass::loadFromClassname('E'));

  ReflectionClass::loadFromClassname('NoSuchClass');
}
