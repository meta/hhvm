<?hh

namespace StrictEnforced;

trait TOwnPackage {
  public static function ownPackageClassnameToClass(string $class): void {
    \HH\classname_to_class($class);
  }
}
