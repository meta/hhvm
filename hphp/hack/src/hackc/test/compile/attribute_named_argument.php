<?hh
// RUN: %hackc compile %s | FileCheck %s

final class NamedArgumentAttr implements HH\ClassAttribute {
  public function __construct(public int $x = 0, public named int $y = 0) {}
}

// CHECK: .fatal [[@LINE+1]]:21,[[@LINE+1]]:23 Parse "Attribute arguments must be literals";
<<NamedArgumentAttr(y=1)>>
class OnlyNamedArgument {}
