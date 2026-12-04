// RUN: %hackc compile-infer --fail-fast %s | FileCheck %s
<<file: __EnableUnstableFeatures('named_parameters')>>

// TEST-CHECK-BAL: define .wrapper $root.named_nullable_default
// CHECK: define .wrapper $root.named_nullable_default($this: *void) : .notnull *HackBool {
// CHECK: local $value: *void
// CHECK: #b0:
// CHECK: // .column 3
// CHECK:   n0 = $builtins.hhbc_is_unset_l(&$value)
// CHECK: // .column 3
// CHECK:   jmp b1, b2
// CHECK: #b1:
// CHECK: // .column 3
// CHECK:   prune ! $builtins.hack_is_true(n0)
// CHECK: // .column 3
// CHECK:   jmp b3
// CHECK: #b2:
// CHECK: // .column 3
// CHECK:   prune $builtins.hack_is_true(n0)
// CHECK: // .column 44
// CHECK:   store &$value <- $builtins.hack_int(7): *HackMixed
// CHECK: // .column 44
// CHECK:   jmp b3
// CHECK: #b3:
// CHECK: // .column 44
// CHECK:   jmp b4
// CHECK: #b4:
// CHECK:   n1: *HackMixed = load &$value
// CHECK:   n2 = $root.named_nullable_default(null, n1)
// CHECK:   ret n2
// CHECK: }
// TEST-CHECK-BAL: define $root.named_nullable_default
// CHECK: define $root.named_nullable_default($this: *void, $value: *HackInt) : .notnull *HackBool {
// CHECK: #b0:
// CHECK: // .column 10
// CHECK:   n0: *HackMixed = load &$value
// CHECK: // .column 10
// CHECK:   n1 = $builtins.hhbc_is_type_null(n0)
// CHECK: // .column 3
// CHECK:   ret n1
// CHECK: }
// TEST-CHECK-1: declare $builtins.hhbc_is_type_null
// CHECK: declare $builtins.hhbc_is_type_null(...): *HackMixed
// TEST-CHECK-1: declare $builtins.hhbc_is_unset_l
// CHECK: declare $builtins.hhbc_is_unset_l(**HackMixed): *HackBool
function named_nullable_default(named ?int $value = 7): bool {
  return $value is null;
}
