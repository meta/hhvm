<?hh

namespace ObjectDeclaration {
  class Object<T> {}
}

namespace ObjectAliasDeclaration {
  newtype object = int;
}

namespace ObjectTypeImport {
  use type \ObjectDeclaration\Object as object;

  function accept(object<int> $_): void {}
}
