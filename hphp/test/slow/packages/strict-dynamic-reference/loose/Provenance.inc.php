<?hh

namespace Loose;

<<__ALWAYS_INLINE>>
function inlined_classname_to_class(string $class): void {
  \HH\classname_to_class($class);
}

function calls_inlined_loader(string $class): void {
  \StrictLoader\inlined_classname_to_class($class);
}

<<__ALWAYS_INLINE>>
function inlined_type_structure(): void {
  \HH\type_structure("StrictNotice\\Target", "T");
}

<<__NEVER_INLINE>>
function calls_inlined_loader_type_structure(): void {
  \StrictLoader\inlined_type_structure();
}
