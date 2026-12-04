<?hh

class NativeTarget {}
class NativeReflection extends ReflectionClass {
  public mixed $value = null;
  public bool $woke = false;
  public function __wakeup(): void {
    $this->woke = $this->getName() === 'NativeTarget' &&
      $this->value === 'NativeTarget';
  }
}

<<__EntryPoint>>
function test_native_wakeup_refs(): void {
  require __DIR__.'/unserialize-refs.inc';
  foreach (vec[false, true] as $streaming) {
    foreach (vec['r', 'R'] as $ref) {
      echo 'streaming='.(int)$streaming.' ref='.$ref."\n";
      // Native data precedes the declared properties, forcing the slow path.
      $object = 'O:16:"NativeReflection":3:{s:7:"'."\0native".
        '";s:12:"NativeTarget";s:5:"value";'.$ref.':3;'.
        's:4:"name";'.$ref.':3;}';
      $second = serialize(new NativeReflection(stdClass::class));
      $result = decode('v:3:{'.$object.$second.$ref.':3;}', $streaming, true);
      var_dump($result[0]->woke && $result[2] === 'NativeTarget');
    }
  }
}
