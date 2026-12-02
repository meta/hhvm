<?hh

<<__EntryPoint>>
function main(): void {
  $a = ImmVector {1};
  $b = Vector {1};
  $eq = $a == $b;
  echo "== ";
  var_dump($eq);
  $neq = $a != $b;
  echo "!= ";
  var_dump($neq);
}
