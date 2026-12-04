<?hh

// HHBBC merges a used trait's 86cinit into the class's; a ternary makes one
// initializer span several blocks.

final class Other {
  const int E = 15;
}

trait T1 {
  const int TC1 = Other::E + 1;
}

trait T2 {
  const int TC1 = Other::E + 1;
  const int TC2 = Other::E + 2;
}

final class C1 {
  use T1;
  const int X = (self::A > self::B ? self::A : self::B) + 1;
  const int A = Other::E + 225;
  const int B = Other::E + 120;
}

final class C2 {
  use T2;
  const int X = (self::A < self::B ? self::A : self::B) + 1;
  const int A = Other::E + 225;
  const int B = Other::E + 120;
}

<<__EntryPoint>>
function main(): void {
  var_dump(C1::X, C1::TC1);
  var_dump(C2::X, C2::TC1, C2::TC2);
}
