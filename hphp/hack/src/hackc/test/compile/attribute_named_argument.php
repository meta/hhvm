<?hh
// RUN: %hackc compile %s | FileCheck %s

final class NamedArgumentAttr implements HH\ClassAttribute {
  public function __construct(public int $x = 0, public named int $y = 0) {}
}

// CHECK: .fatal [[@LINE+1]]:21,[[@LINE+1]]:23 Parse "Attributes do not accept named arguments (`y=`). Please pass arguments positionally.";
<<NamedArgumentAttr(y=1)>>
class OnlyNamedArgument {}
