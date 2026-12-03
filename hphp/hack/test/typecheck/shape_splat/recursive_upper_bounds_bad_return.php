<?hh

<<file: __EnableUnstableFeatures('shape_splat_concrete', 'shape_splat_type_parameters')>>

function recursive_upper_bounds_bad_return<T>(
  shape(...T, 'z' => bool) $row,
): shape(?'p' => shape('a' => int, 'b' => int, ...), ...) where
  T as shape(?'p' => shape(...T, 'a' => int, 'b' => string), ...),
  T as shape(?'p' => shape(...T, 'b' => string, 'c' => bool), ...) {
  return $row;
}
