<?hh

namespace ImplicitOther;

function load_member_target(): void {
  $class = \__hhvm_intrinsics\launder_value(nameof \ImplicitMember\Target)."";
  $class::method();
}
