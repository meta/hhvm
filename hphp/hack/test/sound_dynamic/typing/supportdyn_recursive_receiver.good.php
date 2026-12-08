<?hh

interface Builder {
  abstract const type TNext as Builder with {
    type TNext = this::TNext;
  };
  public function next(): this::TNext;
  public function save(): void;
}

function chained_next(supportdyn<~Builder> $builder): void {
  $builder->next()->next()->save();
}

function chained_plain(supportdyn<Builder> $builder): void {
  $builder->next()->next()->save();
}

function chained_nested(supportdyn<supportdyn<Builder>> $builder): void {
  $builder->next()->next()->save();
}

function chained_generic<TBuilder as Builder>(
  supportdyn<TBuilder> $builder,
): void {
  $builder->next()->next()->save();
}
