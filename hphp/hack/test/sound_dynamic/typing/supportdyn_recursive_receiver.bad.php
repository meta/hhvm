<?hh

interface Builder {
  abstract const type TNext as Builder with {
    type TNext = this::TNext;
  };
  public function next(): this::TNext;
  public function save(int $value): void;
}

function invalid_argument(supportdyn<~Builder> $builder): void {
  $builder->next()->next()->save("wrong");
}

function invalid_plain_argument(supportdyn<Builder> $builder): void {
  $builder->next()->next()->save("wrong");
}
