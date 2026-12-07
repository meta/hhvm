<?hh
<<file:__EnableUnstableFeatures('shape_splat_concrete', 'shape_splat_type_parameters')>>

function closed_suffix<T as shape()>(
  shape('prefix' => string, ...T, 'seed' => int) $s,
  bool $add_a,
  bool $add_b,
): void {
  if ($add_a) {
    $s['a'] = 0;
  }
  if ($add_b) {
    $s['b'] = 0;
  }
  hh_show($s);
}

function ternary_closed_suffix<T as shape()>(
  shape('prefix' => string, ...T, 'seed' => int) $without_a,
  shape('prefix' => string, ...T, 'seed' => int, 'a' => int) $with_a,
  bool $b,
): void {
  hh_show($b ? $with_a : $without_a);
}

function correlated_fields<T as shape()>(shape(...T, 'seed' => int) $s, bool $b): void {
  if ($b) {
    $s['a'] = 0;
    $s['b'] = 0;
  }
  hh_show($s);
}
