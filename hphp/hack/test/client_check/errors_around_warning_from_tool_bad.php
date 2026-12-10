<?hh
function wrong_return(): int { return 'wrong'; }
function always_true(vec<int> $items): void {
  if (null !== $items) {}
}
function later(): bool { return 42; }
