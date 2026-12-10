<?hh

final class NotAnAttribute {
  public function __construct(public named int $level = 0) {}
}

abstract class AbstractAttrBase implements HH\ClassAttribute {
  public function __construct(public named int $level = 0) {}
}

final class PositionalSubclassAttr extends AbstractAttrBase {
  public function __construct(int $level = 0) {
    parent::__construct(level = $level);
  }
}

interface AttrInterface extends HH\ClassAttribute {}

final class PositionalAttr implements AttrInterface {
  public function __construct(public int $level = 0) {}
}

<<PositionalSubclassAttr(1), PositionalAttr(2)>>
class UsesPositionalAttrs {}

function construct_not_an_attribute(): NotAnAttribute {
  return new NotAnAttribute(level = 1);
}
