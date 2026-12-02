<?hh

final class Example {
  public static function test(): void {
    $_ = self::static_method<>;
    $_ = HH\meth_caller(Example::class, 'instance_method');
  }

  public static function static_method(): self::TMissing {
    throw new Exception();
  }

  public function instance_method(): self::TMissing {
    throw new Exception();
  }
}
