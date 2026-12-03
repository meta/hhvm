<?hh
<<file:__EnableUnstableFeatures('like_type_hints', 'shape_splat_expression')>>

<<__NoAutoLikes>>
function spread_independent_bottom(~shape('x' => int) $s, nothing $bottom): nothing {
  return shape(...$s, ...$bottom);
}

function spread_like_bottom<T as nothing>(~T $s): void {
  hh_show(shape(...$s, 'y' => 'value'));
}
