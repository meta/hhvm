<?hh

enum class EnumClassKeys: mixed {
  int INT = 1;
  string STRING = 's';
}

function hint(shape(EnumClassKeys::STRING => int) $s): int {
  return $s[EnumClassKeys::STRING];
}

function operations(shape(...) $s): void {
  $_ = shape(EnumClassKeys::INT => 42);
  $s[EnumClassKeys::STRING] = 42;
  $_ = Shapes::idx($s, EnumClassKeys::STRING);
}
