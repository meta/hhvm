<?hh

final class NamedVariadicAttr implements HH\ClassAttribute {
  public function __construct(public int $x = 0, named int... ) {}
}

<<NamedVariadicAttr(1)>>
class UsesNamedVariadicAttr {}
