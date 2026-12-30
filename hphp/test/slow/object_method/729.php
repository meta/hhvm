<?hh

class A {
  public $a;
  function f() :mixed{
    var_dump($this->a);
  }
  function g() :mixed{
    $this->a = 100;
    self::f();
  }
}
<<__EntryPoint>> function main(): void { echo "Done.\n"; }
