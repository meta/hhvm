<?hh

// HHBBC merges a used trait's 86cinit into the class's; a ternary makes one
// initializer span several blocks.

final class Other {
  const int E = 15;
}

trait T {
  const int TC1 = Other::E + 1;
  const int TC2 = Other::E + 2;
  const int TC3 = Other::E + 3;
}

final class C {
  use T;
  const int X = (self::A > self::B ? self::A : self::B) + 1;
  const int A = Other::E + 225;
  const int B = Other::E + 120;
}

<<__EntryPoint>>
function main(): void {
  var_dump(C::X, C::A, C::B, C::TC1, C::TC2, C::TC3);
}
