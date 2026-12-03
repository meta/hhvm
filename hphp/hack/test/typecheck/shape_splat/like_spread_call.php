<?hh
<<file:__EnableUnstableFeatures(
  'like_type_hints',
  'shape_splat_concrete',
  'shape_splat_expression',
)>>

final class SpreadDefaults {
  const type TOverrides = shape(
    ?'extra' => Traversable<int>,
    ?'title' => string,
  );

  const type TData = shape(...this::TOverrides, 'title' => string);

  public static function example(
    self::TOverrides $overrides,
    (function(): self::TOverrides) $make_overrides,
  ): void {
    self::takesData(shape('title' => 'default', ...$overrides));
    $local = $make_overrides();
    self::takesData(shape('title' => 'default', ...$local));
    self::takesData(shape('title' => 'default', ...$make_overrides()));
    self::takesData(shape(...self::defaults(), ...$overrides));
    self::takesData(shape(...self::defaults(), ...$make_overrides()));
  }

  public static function merge(self::TOverrides $overrides): self::TData {
    return shape(...self::defaults(), ...$overrides);
  }

  private static function takesData(self::TData $_): void {}

  private static function defaults(): self::TData {
    return shape('title' => 'default');
  }
}

function spread_like_shape(
  ~shape('id' => int, 'title' => int) $s,
): ~shape('id' => int, 'title' => string) {
  return shape(...$s, 'title' => 'default');
}
