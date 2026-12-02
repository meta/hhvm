<?hh

<<__EntryPoint>>
function main(): void {
  $a = new DateTime('2000-01-01T00:00:00+00:00');
  $b = new DateTimeImmutable('2000-01-01T00:00:00+00:00');
  $eq = $a == $b;
  echo "== ";
  var_dump($eq);
  $neq = $a != $b;
  echo "!= ";
  var_dump($neq);
}
