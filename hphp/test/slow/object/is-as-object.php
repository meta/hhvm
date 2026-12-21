<?hh
<<file:__EnableUnstableFeatures('object_type')>>

function target(): void {}

function check_object(mixed $value): void {
  echo "is: ";
  var_dump($value is object);
  echo "as: ";
  try {
    $value as object;
    echo "pass\n";
  } catch (TypeAssertionException $e) {
    echo $e->getMessage()."\n";
  }
}

<<__EntryPoint>>
function main(): void {
  foreach (dict[
    'instance' => new stdClass(),
    'closure' => () ==> {},
    'function pointer' => target<>,
    'meth_caller' => meth_caller(Vector::class, 'count'),
    'incomplete class' => unserialize('O:7:"Missing":0:{}'),
    'class pointer' => HH\classname_to_class(stdClass::class),
    'vec' => vec[],
    'string' => 'not an object',
    'null' => null,
  ] as $label => $value) {
    echo "=== ".$label." ===\n";
    check_object(__hhvm_intrinsics\launder_value($value));
  }
}
