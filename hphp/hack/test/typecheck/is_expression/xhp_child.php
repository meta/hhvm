<?hh

enum XHPChildTestEnum: int {
  A = 1;
}

// Strings, ints, floats and enums are XHP children, so none of these checks
// is always false.
function xhp_child_is_string(XHPChild $x): bool {
  return $x is string;
}

function xhp_child_is_int(XHPChild $x): bool {
  return $x is int;
}

function xhp_child_is_float(XHPChild $x): bool {
  return $x is float;
}

function xhp_child_is_num(XHPChild $x): bool {
  return $x is num;
}

function xhp_child_is_arraykey(XHPChild $x): bool {
  return $x is arraykey;
}

function xhp_child_is_enum(XHPChild $x): bool {
  return $x is XHPChildTestEnum;
}

function arraykey_is_xhp_child(arraykey $x): bool {
  return $x is XHPChild;
}

function mixed_vec_filter(vec<XHPChild> $children): vec<string> {
  $strings = vec[];
  foreach ($children as $child) {
    if ($child is string) {
      $strings[] = $child;
    }
  }
  return $strings;
}

// A bool is not an XHP child.
function xhp_child_is_bool(XHPChild $x): bool {
  return $x is bool;
}
