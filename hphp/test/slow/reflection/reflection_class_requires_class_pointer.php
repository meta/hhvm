<?hh

class C {}

function show(string $label, (function(): ReflectionClass) $make): void {
  try {
    echo $label.": ".$make()->getName()."\n";
  } catch (InvalidArgumentException $e) {
    echo $label.": ".$e->getMessage()."\n";
  }
}

<<__EntryPoint>>
function main_reflection_class_requires_class_pointer(): void {
  set_error_handler((int $_errno, string $msg) ==> {
    throw new InvalidArgumentException($msg);
  });

  show('class pointer', () ==> new ReflectionClass(C::class));
  show(
    'classname_to_class',
    () ==> new ReflectionClass(HH\classname_to_class(nameof C)),
  );
  show('ReflectionObject', () ==> new ReflectionObject(new C()));

  show('string', () ==> new ReflectionClass('C'));
  show('object', () ==> new ReflectionClass(new C()));
  show('int', () ==> new ReflectionClass(42));
}
