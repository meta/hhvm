<?hh

const int MIN_LITERAL = -9223372036854775808;

<<__EntryPoint>>
function main(): void {
  $x = -9223372036854775808;
  var_dump($x, MIN_LITERAL);
}
