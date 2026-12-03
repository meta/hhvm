<?hh
<<file:__EnableUnstableFeatures(
  'shape_splat_concrete',
  'shape_splat_type_parameters',
  'type_const_super_bound',
)>>

abstract class ShapeSplatLowerBound {
  abstract const type TA as shape(...);
  abstract const type TAll super shape(...this::TA, 'x' => int);

  final public function all(shape(...this::TA, 'x' => int) $all): this::TAll {
    return $all;
  }
}
