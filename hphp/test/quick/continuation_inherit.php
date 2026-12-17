<?hh

function derp() :void{
  include 'continuation_inherit.inc';
}
<<__EntryPoint>> function main(): void {
$rc = new ReflectionClass(Generator::class);
var_dump($rc->isFinal());

derp();
}
