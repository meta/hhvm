<?hh

<<file: __EnableUnstableFeatures('shape_splat_concrete', 'shape_splat_type_parameters')>>

function recursive_upper_bounds<T as shape(...)>(
  shape(...T, 'z' => bool) $row,
): void where
  T as shape(?'p' => shape(...T, 'a' => int), ...),
  T as shape(?'p' => shape(...T, 'b' => string), ...) {
  needs_a($row);
  needs_b($row);
}

function needs_a(shape(?'p' => shape('a' => int, ...), ...) $_): void {}

function needs_b(shape(?'p' => shape('b' => string, ...), ...) $_): void {}

function nonrecursive_upper_bounds<T as shape(...)>(
  shape(...T, 'z' => bool) $row,
): shape(?'p' => shape('a' => int, 'b' => string, ...), ...) where
  T as shape(?'p' => shape('a' => int, ...), ...),
  T as shape(?'p' => shape('b' => string, ...), ...) {
  return $row;
}
