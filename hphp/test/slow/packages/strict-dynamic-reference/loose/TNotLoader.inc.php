<?hh

namespace Loose;

trait TNotLoader {
  public static function nonLoaderTraitClassnameToClass(string $class): void {
    \HH\classname_to_class($class);
  }
}
