<?hh

class C {
  public int $p = 0;
  public function m(): void {}
}

// $class is public, so code outside systemlib can write to it. Its soft type
// turns a write of the wrong type into a warning instead of a fatal.
<<__EntryPoint>>
function main(): void {
  set_error_handler((int $errno, string $errstr, ...$_) ==> {
    echo "[$errno] $errstr\n";
    return true;
  });
  $rp = new ReflectionProperty(C::class, 'p');
  $rm = new ReflectionMethod(C::class, 'm');
  $rp->class = 1;
  $rm->class = 1;
  var_dump($rp->class, $rm->class);
}
