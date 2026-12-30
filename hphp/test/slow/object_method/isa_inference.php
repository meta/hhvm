<?hh

class X {
  <<__DynamicallyCallable>> static function foo() :mixed{ var_dump(__METHOD__); }
}

function test(string $s) :mixed{
  if (is_a($s, 'X', true)) {
    $s::foo();
  }
  if (is_a($s, 'X', false)) {
    $s::foo();
  }
  if (is_a($s, 'X')) {
    $s::foo();
  }
}


<<__EntryPoint>>
function main_isa_inference() :mixed{
  test('X');
}
