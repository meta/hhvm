<?hh

class P {
  public static ?vec<int> $v = null;
  public static ?vec<int> $redeclared = null;
  protected static ?vec<int> $protected_prop = null;
  private static ?vec<int> $private_prop = null;
  <<__LSB>>
  public static ?vec<int> $lsb = null;

  public static function init(int $n): void {
    self::$protected_prop = vec[$n];
    self::$private_prop = vec[$n];
  }
}

class C extends P {}

class R extends P {
  public static ?vec<int> $redeclared = null;
}

<<__EntryPoint>>
function main(): void {
  $n = time();
  P::init($n);
  C::$v = vec[$n];
  P::$redeclared = vec[$n];
  R::$redeclared = vec[$n];
  P::$lsb = vec[$n];
  C::$lsb = vec[$n];
  R::$lsb = vec[$n];

  $per_prop = objprof_get_data_extended(OBJPROF_FLAGS_PER_PROPERTY);
  foreach (vec[
    'C::v', 'R::v', 'C::redeclared',
    'C::protected_prop', 'R::protected_prop',
    'C::private_prop', 'R::private_prop',
  ] as $key) {
    invariant(!array_key_exists($key, $per_prop), 'Aliased row: %s', $key);
  }

  $owned_props = dict[
    'P' => vec['v', 'redeclared', 'protected_prop', 'private_prop', 'lsb'],
    'C' => vec['lsb'],
    'R' => vec['redeclared', 'lsb'],
  ];
  $by_class = objprof_get_data_extended();
  foreach ($owned_props as $cls => $props) {
    $bytes = 0;
    foreach ($props as $prop) {
      $key = $cls.'::'.$prop;
      invariant(array_key_exists($key, $per_prop), 'Missing row: %s', $key);
      invariant($per_prop[$key]['bytes'] > 16, 'Missing vec bytes: %s', $key);
      $bytes += $per_prop[$key]['bytes'];
    }
    invariant(
      $by_class[$cls.'::SPropCache']['bytes'] === $bytes,
      'Class total includes aliased storage: %s',
      $cls,
    );
  }
  echo "OK\n";
}
