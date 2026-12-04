<?hh

<<file:__EnableUnstableFeatures('class_const_default')>>

// HHBBC merges an inherited abstract constant's default 86cinit into the
// class's; a ternary makes one initializer span several blocks.

final class Other {
  const int E = 15;
}

interface I {
  abstract const int Y1 = Other::E + 1;
  abstract const int Y2 = Other::E + 2;
  abstract const int Y3 = Other::E + 3;
}

final class C implements I {
  const int X = (self::A > self::B ? self::A : self::B) + 1;
  const int A = Other::E + 225;
  const int B = Other::E + 120;
}

<<__EntryPoint>>
function main(): void {
  var_dump(C::X, C::Y1, C::Y2, C::Y3);
}
