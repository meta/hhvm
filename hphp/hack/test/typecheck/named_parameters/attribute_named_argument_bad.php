<?hh
// Each named attribute argument gets one parse error and is left out of the arguments.

final class NamedArgumentAttr
  implements HH\ClassAttribute, HH\FunctionAttribute, HH\ParameterAttribute {
  public function __construct(public int $x = 0, public named int $y = 0) {}
}

<<NamedArgumentAttr(y=1)>>
class OnlyNamedArgument {}

<<NamedArgumentAttr(y=1, 2)>>
class NamedThenPositionalArgument {}

<<NamedArgumentAttr(1, y=2)>>
function positional_then_named_argument(
  <<NamedArgumentAttr(x=3)>> int $names_a_positional_parameter,
): void {}
