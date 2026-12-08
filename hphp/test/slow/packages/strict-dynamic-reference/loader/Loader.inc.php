<?hh

namespace StrictLoader;

function new_instance(string $class): void {
  new $class();
}

function new_constant_string(): void {
  $class = "StrictEnforced\\Target";
  new $class();
}

function static_method(string $class): void {
  $class::method();
}

function classname_to_class(string $class): void {
  \HH\classname_to_class($class);
}

function closure_classname_to_class(string $class): void {
  (() ==> \HH\classname_to_class($class))();
}

function call((function(): void) $f): void {
  $f();
}

function literal_classname_to_class(): void {
  \HH\classname_to_class(nameof \StrictEnforced\Allowed);
}

function via_outside_helper(string $class): void {
  \Loose\classname_to_class($class);
}

function dynamic_class_meth(string $class): void {
  \HH\dynamic_class_meth($class, "method");
}

function internal_static_method(): int {
  $class = "StrictInternalTarget";
  return $class::answer();
}

function type_structure(string $class): void {
  \HH\type_structure($class, "T");
}
