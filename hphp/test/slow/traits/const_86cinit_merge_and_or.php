<?hh

// HHBBC merges a used trait's 86cinit into the class's; `&&` and `||` make
// one initializer span several blocks.

final class Other {
  const int E = 15;
}

trait T {
  const int TC = Other::E + 1;
}

final class C {
  use T;
  const bool AND = Other::E > 1 && Other::E < 100;
  const bool OR = Other::E < 1 || Other::E > 100;
}

<<__EntryPoint>>
function main(): void {
  var_dump(C::AND, C::OR, C::TC);
}
