<?hh

// Statics that subclasses inherit are laid out before private non-LSB ones.
// Reflection keeps declaration order; get_class_vars follows the layout.
trait T {
  private static int $tPriv = 6;
  public static int $tPub = 7;
}

class P {
  use T;
  private static int $p1 = 1;
  public static int $p2 = 2;
  private static int $p3 = 3;
  <<__LSB>> private static int $p4 = 4;
  protected static int $p5 = 5;

  public static function varsInside(): darray<string, mixed> {
    return get_class_vars(P::class);
  }

  public static function values(): vec<int> {
    return vec[
      static::$p1, static::$p2, static::$p3, static::$p4, static::$p5,
      static::$tPriv, static::$tPub,
    ];
  }
}

final class Q extends P {
  private static int $q1 = 10;
  public static int $q2 = 20;
}

function static_names(string $cls): vec<string> {
  $names = vec[];
  $props = (new ReflectionClass(HH\classname_to_class($cls)))
    ->getProperties(ReflectionProperty::IS_STATIC);
  foreach ($props as $prop) {
    $names[] = $prop->getName();
  }
  return $names;
}

<<__EntryPoint>>
function main(): void {
  echo implode(' ', static_names('P')), "\n";
  echo implode(' ', static_names('Q')), "\n";
  echo implode(' ', array_keys(get_class_vars('P'))), "\n";
  echo implode(' ', array_keys(P::varsInside())), "\n";
  echo implode(' ', P::values()), "\n";
  echo implode(' ', vec[Q::$p2, Q::$q2, Q::$tPub]), "\n";
}
