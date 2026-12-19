<?hh
<<file:__EnableUnstableFeatures('object_type')>>

namespace ObjectTypeTest;

class C {
  const type T = object;
}

<<__EntryPoint>>
function main(): void {
  $ts = \HH\type_structure(C::class, 'T');
  \var_dump($ts);
  \HH\invariant($ts['kind'] === \HH\TypeStructureKind::OF_OBJECT, 'kind mismatch');
}
