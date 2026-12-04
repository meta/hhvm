<?hh
<<file:__EnableUnstableFeatures('class_type')>>

// Systemlib's own ReflectionClass construction must not raise the notice.

class Base {
  const type TBase = int;
  public int $p = 0;
  public static int $sp = 0;
  public function f(int $x): void {}
}

class C extends Base {}

<<__EntryPoint>>
function main_reflection_class_non_class_notice_systemlib(): void {
  set_error_handler((int $_errno, string $msg) ==> {
    if (strpos($msg, 'non-class argument') !== false) {
      echo "NOTICE: ".$msg."\n";
      return true;
    }
    return false;
  });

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

  echo "done\n";
}
