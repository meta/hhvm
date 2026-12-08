<?hh

namespace StrictLoader;

function make_classname_to_class(): (function(string): void) {
  return (string $class) ==> {
    \HH\classname_to_class($class);
  };
}

<<__ALWAYS_INLINE>>
function inlined_classname_to_class(string $class): void {
  \HH\classname_to_class($class);
}

function calls_inlined_outside_helper(string $class): void {
  \Loose\inlined_classname_to_class($class);
}

<<__ALWAYS_INLINE>>
function inlined_type_structure(): void {
  \HH\type_structure("StrictNotice\\Target", "T");
}

<<__NEVER_INLINE>>
function calls_inlined_outside_type_structure(): void {
  \Loose\inlined_type_structure();
}
