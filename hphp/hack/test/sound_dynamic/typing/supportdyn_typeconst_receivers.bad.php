<?hh

<<__SupportDynamicType>>
interface Box {
  abstract const type T as arraykey;
  public function get(): this::T;
  public function take(this::T $value): void;
}

<<__SupportDynamicType>>
final class IntBox implements Box {
  const type T = int;
  public function get(): int {
    return 1;
  }
  public function take(int $value): void {}
}

<<__SupportDynamicType>>
final class StringBox implements Box {
  const type T = string;
  public function get(): string {
    return "text";
  }
  public function take(string $value): void {}
}

function same_receiver(supportdyn<Box> $box): void {
  $box->take($box->get());
}

function different_receivers(supportdyn<Box> $a, supportdyn<Box> $b): void {
  $a->take($b->get());
}

function concrete_mismatch(): void {
  different_receivers(new IntBox(), new StringBox());
}
