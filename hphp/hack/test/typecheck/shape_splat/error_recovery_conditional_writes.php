<?hh
<<file:__EnableUnstableFeatures('shape_splat_concrete')>>

function invalid_splat(shape(...int, ...) $s, bool $b): void {
  if ($b) { $s['a'] = 0; }
  if ($b) { $s['b'] = 0; }
  if ($b) { $s['c'] = 0; }
  if ($b) { $s['d'] = 0; }
  if ($b) { $s['e'] = 0; }
  if ($b) { $s['f'] = 0; }
  if ($b) { $s['g'] = 0; }
  if ($b) { $s['h'] = 0; }
  if ($b) { $s['i'] = 0; }
  if ($b) { $s['j'] = 0; }
  if ($b) { $s['k'] = 0; }
  if ($b) { $s['l'] = 0; }
}

function missing_splat(
  shape('prefix' => string, ...Missing, 'seed' => int) $s,
  bool $b,
): void {
  if ($b) { $s['a'] = 0; }
  if ($b) { $s['b'] = 0; }
  if ($b) { $s['c'] = 0; }
  if ($b) { $s['d'] = 0; }
  if ($b) { $s['e'] = 0; }
  if ($b) { $s['f'] = 0; }
  if ($b) { $s['g'] = 0; }
  if ($b) { $s['h'] = 0; }
  if ($b) { $s['i'] = 0; }
  if ($b) { $s['j'] = 0; }
  if ($b) { $s['k'] = 0; }
  if ($b) { $s['l'] = 0; }
  hh_show($s);
}

function missing_typeconst_splat(shape(...Missing::T, ...) $s, bool $b): void {
  if ($b) { $s['a'] = 0; }
  if ($b) { $s['b'] = 0; }
  if ($b) { $s['c'] = 0; }
  if ($b) { $s['d'] = 0; }
  if ($b) { $s['e'] = 0; }
  if ($b) { $s['f'] = 0; }
  if ($b) { $s['g'] = 0; }
  if ($b) { $s['h'] = 0; }
  if ($b) { $s['i'] = 0; }
  if ($b) { $s['j'] = 0; }
  if ($b) { $s['k'] = 0; }
  if ($b) { $s['l'] = 0; }
}

function preserve_known_field(shape(...int, 'known' => string) $s): int {
  return $s['known'];
}
