<?hh

interface TaggingAttribute extends HH\ClassAttribute {}

final class ThroughInterfaceAttr implements TaggingAttribute {
  public function __construct(public named int $level = 0) {}
}

abstract class NamedConstructorBase {
  public function __construct(public named int $level = 0) {}
}

final class InheritedConstructorAttr
  extends NamedConstructorBase
  implements HH\ClassAttribute {}

trait NamedConstructorTrait {
  public function __construct(named int $level = 0) {}
}

final class TraitConstructorAttr implements HH\ClassAttribute {
  use NamedConstructorTrait;
}

class PositionalParentAttr implements HH\ClassAttribute {
  public function __construct(public int $x = 0) {}
}

final class NamedChildAttr extends PositionalParentAttr {
  public function __construct(named int $level = 0) {
    parent::__construct($level);
  }
}
