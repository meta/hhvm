<?hh

enum class EnumClassKeys: mixed {
  int INT = -1;
  string STRING = 's';
  int COMPUTED = 1 + 2;
}

function read_key(shape(EnumClassKeys::STRING => int) $s): int {
  return $s[EnumClassKeys::STRING];
}

function operations(shape(...) $s): void {
  $_ = shape(EnumClassKeys::INT => 42);
  $s[EnumClassKeys::STRING] = 42;
  $_ = Shapes::idx($s, EnumClassKeys::STRING);
}

function wrong_int_field_type(shape(EnumClassKeys::INT => int) $s): string {
  return $s[EnumClassKeys::INT];
}

function wrong_string_field_type(shape(EnumClassKeys::STRING => int) $s): string {
  return $s[EnumClassKeys::STRING];
}

function computed_key(shape(EnumClassKeys::COMPUTED => int) $_): void {}
