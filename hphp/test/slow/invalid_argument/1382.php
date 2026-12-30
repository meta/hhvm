<?hh

function bar($a) :mixed{
 return $a;
 }
function baz($a) :mixed{
 return $a;
 }
function foo($x) :mixed{
  return baz(bar($x));
}
<<__EntryPoint>> function main(): void { echo "Done.\n"; }
