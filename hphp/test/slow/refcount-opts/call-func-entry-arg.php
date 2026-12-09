<?hh

final class Formatter {
  const dict<string, int> TYPES = dict['names' => 4, 'other' => 4, 'row' => 1];

  private static function equals(mixed $a, mixed $b): bool {
    if ($a is KeyedContainer<_, _> && $b is KeyedContainer<_, _>) {
      if (count($a) !== count($b)) return false;
      foreach ($a as $k => $v) {
        if (!array_key_exists($k, $b) || !self::equals($v, $b[$k])) {
          return false;
        }
      }
      return true;
    }
    return $a === $b;
  }

  private static function changed(
    string $name,
    mixed $value,
    dict<string, mixed> $existing,
    bool $unused,
  ): bool {
    return !array_key_exists($name, $existing) ||
      !self::equals($existing[$name], $value);
  }

  public function clean(string $name, int $type, mixed $value, bool $u): mixed {
    switch ($type) {
      case 4:
        $value = json_decode(json_encode($value), false, 512, JSON_FB_DARRAYS);
        break;
      default:
        break;
    }
    return $value;
  }

  public function prepare(
    dict<string, mixed> $attrs,
    bool $skip = false,
  ): (dict<string, mixed>, dict<string, mixed>) {
    $existing = dict['type' => 1, 'ctime' => 0, 'features' => dict[]];
    $new = $existing;
    $data = dict[];
    foreach ($attrs as $name => $value) {
      $type = self::TYPES[$name];
      $value = $this->clean($name, $type, $value, false);
      // $value is the only owner of the fresh json_decode() result here, and
      // changed() consumes the reference passed to it.
      if (!$skip && !self::changed($name, $value, $existing, false)) {
        continue;
      }
      $data[$name] = $value;
      $new[$name] = $value;
    }
    return tuple($data, $new);
  }
}

<<__EntryPoint>>
function main(): void {
  $f = new Formatter();
  $ok = true;
  for ($i = 0; $i < 3000; $i++) {
    $names = vec[];
    for ($j = 0; $j <= $i % 13; $j++) $names[] = 'n'.$j;
    $attrs = dict['names' => $names];
    if ($i % 4 === 0) {
      $attrs['row'] = $i;
      $attrs['other'] = vec['g'.$i];
    }
    list($data, $new) = $f->prepare($attrs);
    $ok = $ok && $data['names'] === dict($names) &&
      $new['names'] === $data['names'];
  }
  var_dump($ok);
}
