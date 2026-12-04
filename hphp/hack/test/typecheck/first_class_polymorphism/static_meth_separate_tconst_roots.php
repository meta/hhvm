<?hh
<<file: __EnableUnstableFeatures('polymorphic_function_hints')>>

class Separate {
  const type T = int;
  const type TContainer = ContainerWithType;
  const type TAlias = Separate::TContainer;

  public static function take(this::T $x, Separate::T $_): this::T {
    return $x;
  }

  public static function take_nested(
    this::TAlias::T $x,
    Separate::TAlias::T $_,
  ): this::TAlias::T {
    return $x;
  }
}

class ContainerWithType {
  const type T = string;
}

function test(): void {
  $take = Separate::take<>;
  hh_expect_equivalent<HH\FunctionRef<(readonly function(int, int): int)>>($take);

  $take_nested = Separate::take_nested<>;
  hh_expect_equivalent<
    HH\FunctionRef<(readonly function(string, string): string)>,
  >($take_nested);
}
