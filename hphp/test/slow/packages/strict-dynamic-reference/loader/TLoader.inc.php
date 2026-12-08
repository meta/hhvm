<?hh

namespace StrictLoader;

trait TLoader {
  public static function loaderTraitClassnameToClass(string $class): void {
    \HH\classname_to_class($class);
  }
}
