<?hh

// `is_named` is set on named parameters only, and is absent on positional
// ones, for functions as well as methods.

function print_params(string $label, ?HH\ExtDeclSignature $signature): void {
  echo $label.":\n";
  foreach ($signature['params'] ?? vec[] as $param) {
    $kind = ($param['is_named'] ?? false) ? 'named' : 'positional';
    echo '  '.$param['name'].': '.$kind."\n";
  }
}

<<__EntryPoint>>
function main(): void {
  // Get the autoloader to initialize
  HH\autoload_is_native();

  $instance = HH\FileDecls::parseText('<?hh
  <<file: __EnableUnstableFeatures("named_parameters")>>

  function f(int $x, named string $a = "a"): void {}

  class C {
    public function m(named int $a, string $y): void {}
    public static function sm(int $x, named string $a = "a", named int $b = 2): void {}
  }
  ');

  echo "Error: ".($instance->getError() ?? 'null')."\n";
  print_params('f', $instance->getFileFunc('f')['signature'] ?? null);
  print_params('C::m', $instance->getMethod('C', 'm')['signature'] ?? null);
  print_params(
    'C::sm',
    $instance->getStaticMethod('C', 'sm')['signature'] ?? null,
  );
}
