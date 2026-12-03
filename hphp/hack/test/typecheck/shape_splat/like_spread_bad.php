<?hh
<<file:__EnableUnstableFeatures('like_type_hints', 'shape_splat_expression')>>

<<__NoAutoLikes>>
function spread_retains_dynamic(
  ~shape('x' => int) $s,
): shape('x' => int, 'y' => string) {
  return shape(...$s, 'y' => 'value');
}

function spread_retains_field_type(
  ~shape('x' => int) $s,
): ~shape('x' => string, 'y' => string) {
  return shape(...$s, 'y' => 'value');
}

<<__NoAutoLikes>>
function dynamic_spread_keeps_open_row(
  dynamic $s,
): shape('x' => int, 'y' => string) {
  return shape(...$s, 'x' => 1, 'y' => 'value');
}

<<__NoSupportDynamicType>>
class NonSdtShapeField {}

function spread_may_retain_non_sdt_field(~shape('x' => int) $s): dynamic {
  return shape('x' => new NonSdtShapeField(), ...$s);
}
