<?hh

interface RecursiveAssertionBuilder {
  abstract const type TNext as RecursiveAssertionBuilder with {
    type TNext = this::TNext;
  };

  public function setFloat<T as ?float>(T $value): this::TNext;
  public function setString<T as string>(T $value): this::TNext;
}

function required_mixed_assertion(
  RecursiveAssertionBuilder $builder,
  dict<string, mixed> $values,
): void {
  $next = $builder->setFloat(1.0)->setFloat(2.0);
  foreach ($values as $value) {
    $next->setFloat($value as ?float);
  }
}

function required_nullable_assertion(
  RecursiveAssertionBuilder $builder,
  ?string $value,
): void {
  $next = $builder->setString('a')->setString('b');
  $next->setString($value as nonnull);
  $value as nonnull;
}

function redundant_assertion(
  RecursiveAssertionBuilder $builder,
  string $value,
): void {
  $next = $builder->setString('a')->setString('b');
  $next->setString($value as nonnull);
}
