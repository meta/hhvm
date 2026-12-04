<?hh
<<file: __EnableUnstableFeatures('polymorphic_function_hints')>>

abstract class Separate {
  abstract const type T as arraykey;
  const type TFixed = int;

  public function take(this::T $x, Separate::TFixed $_): this::T {
    return $x;
  }
}

final class StringSeparate extends Separate {
  const type T = string;
}

function test(StringSeparate $receiver): void {
  $take = meth_caller(Separate::class, 'take');
  hh_expect_equivalent<HH\FunctionRef<(readonly function<T as arraykey>(
    Separate with { type T = T },
    T,
    int,
  ): T)>>($take);
  hh_expect_equivalent<string>($take($receiver, 'receiver type', 1));
  $take($receiver, 1, 1);
}
