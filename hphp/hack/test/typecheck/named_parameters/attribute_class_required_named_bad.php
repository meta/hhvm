<?hh

final class RequiredNamedAttr implements HH\ClassAttribute {
  public function __construct(public named string $owner) {}
}

<<RequiredNamedAttr>>
class UsesRequiredNamedAttr {}

function construct_required_named_attr_directly(): RequiredNamedAttr {
  return new RequiredNamedAttr(owner = 'team');
}
