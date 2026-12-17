<?hh

/*
 * PHP_INT_MIN / -1 is the one int division whose quotient does not fit in an
 * int: at runtime Div gives the float 2^63. hackc's constant folder checked
 * for an exact division with PHP_INT_MIN % -1, which overflows, so the Rust
 * folder panicked and the panic aborted HHVM while it compiled this file.
 *
 * hackc folds every expression below except the last one, which runs at
 * runtime. All of them must give the float 2^63.
 */

const num TOP_LEVEL = (-9223372036854775807 - 1) / -1;

class C {
  const num X = (-9223372036854775807 - 1) / -1;
}

function default_value(num $x = (-9223372036854775807 - 1) / -1): num {
  return $x;
}

<<__EntryPoint>>
function main(): void {
  $quotients = vec[
    (-9223372036854775807 - 1) / -1,
    TOP_LEVEL,
    C::X,
    default_value(),
    __hhvm_intrinsics\launder_value(PHP_INT_MIN) /
      __hhvm_intrinsics\launder_value(-1),
  ];
  foreach ($quotients as $q) {
    var_dump($q, $q === 9223372036854775808.0);
  }
}
