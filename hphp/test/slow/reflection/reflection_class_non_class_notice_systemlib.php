<?hh
<<file:__EnableUnstableFeatures('class_type')>>

// Systemlib's own ReflectionClass construction must not raise the notice.

class Base {
  const type TBase = int;
  public function f(): void {}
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

  echo "done\n";
}
