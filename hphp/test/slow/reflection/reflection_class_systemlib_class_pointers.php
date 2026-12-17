<?hh
<<file:__EnableUnstableFeatures('class_type')>>

// Systemlib's own ReflectionClass construction must pass class pointers.

interface I1 {}
interface I2 extends I1 {}

trait T {}

class Base implements I2 {
  const type TBase = int;
  public int $p = 0;
  public static int $sp = 0;
  public function f(int $x): void {}
  public static function closure(): (function(): void) {
    return () ==> {};
  }
}

class C extends Base {
  use T;
}

trait TReq {
  require extends Base;
  require implements I1;
}

trait TMissingReq {
  require extends MissingBase;
}

function print_classes(dict<string, ReflectionClass> $classes): void {
  foreach ($classes as $name => $class) {
    echo " ".$name." => ".$class->getName();
  }
  echo "\n";
}

<<__EntryPoint>>
function main_reflection_class_systemlib_class_pointers(): void {
  echo "ReflectionMethod: ";
  echo (new ReflectionMethod(C::class, 'f'))->getDeclaringClass()->getName();
  echo "\n";

  echo "ReflectionTypeConstant: ";
  echo (new ReflectionTypeConstant(C::class, 'TBase'))
    ->getDeclaringClass()
    ->getName();
  echo "\n";

  echo "ReflectionProperty: ";
  echo (new ReflectionProperty(C::class, 'p'))->getDeclaringClass()->getName();
  echo "\n";

  echo "ReflectionProperty (static): ";
  echo (new ReflectionProperty(C::class, 'sp'))->getDeclaringClass()->getName();
  echo "\n";

  $c = new C();
  $c->dyn = 0;
  echo "ReflectionProperty (dynamic): ";
  echo (new ReflectionProperty($c, 'dyn'))->getDeclaringClass()->getName();
  echo "\n";

  echo "ReflectionParameter: ";
  echo (new ReflectionMethod(C::class, 'f'))
    ->getParameters()[0]
    ->getDeclaringClass()
    ?->getName();
  echo "\n";

  $info = dict['name' => 'x', 'class' => 'C', 'function' => 'gone'];
  echo "ReflectionParameter (caller-supplied info): ";
  echo (new ReflectionParameter(null, null, $info))
    ->getDeclaringClass()
    ?->getName();
  echo "\n";

  $rc = new ReflectionClass(C::class);
  echo "getTraits:";
  print_classes($rc->getTraits());
  echo "getInterfaces:";
  print_classes($rc->getInterfaces());
  echo "getRequirements:";
  print_classes((new ReflectionClass(TReq::class))->getRequirements());

  try {
    (new ReflectionClass(TMissingReq::class))->getRequirements();
  } catch (ReflectionException $e) {
    echo "getRequirements (missing): ".$e->getMessage()."\n";
  }

  echo "getParentClass: ";
  $parent = (new ReflectionClass(C::class))->getParentClass();
  echo $parent is ReflectionClass ? $parent->getName() : 'none';
  echo "\n";

  echo "getClosureScopeClass: ";
  echo (new ReflectionFunction(C::closure()))->getClosureScopeClass()?->getName();
  echo "\n";
  echo "getClosureScopeClass (unscoped): ";
  echo (new ReflectionFunction(() ==> {}))->getClosureScopeClass()?->getName()
    ?? 'none';
  echo "\n";

  echo "done\n";
}
