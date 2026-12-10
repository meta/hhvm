<?hh

final class OptionalNamedAttr implements HH\MethodAttribute {
  public function __construct(
    public string $reason,
    public named bool $strict = false,
  ) {}
}

class UsesOptionalNamedAttr {
  <<OptionalNamedAttr('legacy')>>
  public function m(): void {}
}

function construct_optional_named_attr_directly(): OptionalNamedAttr {
  return new OptionalNamedAttr('legacy', strict = true);
}
