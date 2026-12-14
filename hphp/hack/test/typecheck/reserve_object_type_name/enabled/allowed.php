<?hh

// KP: These syntax nodes skip checking for reserved words.

namespace ObjectBuiltinImport {
  use type \HH\object;
  use type \HH\arraykey;

  function object(): void {}
  function arraykey(): void {}

  const int object = 1;
  const int arraykey = 1;
}

namespace ObjectTypeImport {
  use type \Other\Thing as object;
  use type \Other\Thing2 as nonnull; // `as arraykey` creates a missing syntax node.
}

namespace ObjectGeneralImport {
  use \Other\Thing as Object;
  use \Other\Thing2 as Arraykey;
}

namespace ObjectImplicitImport {
  use type \Other\object;
  use type \Other\arraykey;
}
