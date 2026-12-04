<?hh

// HHBBC merges a used trait's 86cinit into the class's; a ternary in the
// trait's initializer makes it span several blocks.

final class Other {
  const int E = 15;
}

trait T {
  const int TC = (Other::E > 10 ? Other::E : 10) + 1;
}

final class C {
  use T;
  const int B = Other::E + 120;
}

<<__EntryPoint>>
function main(): void {
  var_dump(C::B, C::TC);
}
