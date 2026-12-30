<?hh

<<__EntryPoint>>
function main(): void {
  $values = vec[
    0.0,
    -1.0 * 0.0,
    1.0,
    -1.0,
    42.0,
    1e13,
    1.5,
    -1.5,
    1e20,
    1e-5,
    \INF,
    -\INF,
    \NAN,
    vec[1.0, 1],
    dict['f' => 0.0, 'i' => 0],
  ];

  foreach ($values as $v) {
    \var_export($v);
    echo "\n";
    \var_dump(\var_export($v, true));
    \var_dump(\var_export_pure($v));
  }
}
