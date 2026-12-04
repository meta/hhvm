<?hh

class DecodeWarnings {
  public static int $count = 0;
}

function decode(string $input, bool $streaming, bool $allow_classes): mixed {
  if ($streaming) {
    // A raw zstd block exercises streaming without a compression extension.
    invariant(strlen($input) < 131072, 'Input must fit in one zstd block');
    $input = "\x28\xb5\x2f\xfd\x00\x38".
      substr(pack('V', (strlen($input) << 3) | 1), 0, 3).$input;
  }
  return unserialize(
    $input,
    dict['zstd' => $streaming, 'allowed_classes' => $allow_classes],
  );
}

function native_data(string $value): string {
  return 'O:8:"stdClass":1:{s:7:"'."\0native".'";'.$value.'}';
}
