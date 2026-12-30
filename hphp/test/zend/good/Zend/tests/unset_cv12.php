<?hh
function foo() :mixed{\HH\global_unset("x");}
<<__EntryPoint>>
function main_entry(): void {
  $x = 1;
  foo();
  echo "ok\n";
}
