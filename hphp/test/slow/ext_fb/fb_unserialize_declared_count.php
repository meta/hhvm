<?hh

// A list or set states its element count before its elements. That count is
// part of the input, so it must not decide how much memory is set aside before
// any element has arrived.

// A container declaring `$count` elements and then holding none: `$code` is the
// container, 6 is the 32-bit integer that carries the count, 1 ends it.
function declared(int $code, int $count): string {
  return chr($code).chr(6).pack('N', $count).chr(1);
}

function show(string $what, mixed $r, bool $ok): void {
  echo $what, ': ok=', $ok ? 'true' : 'false', ' count=',
    count($r as Container<_>), "\n";
}

<<__EntryPoint>>
function main(): void {
  ini_set('memory_limit', '32M');

  $list = 19;
  $set = 20;
  $cases = vec[
    tuple('vec declaring 2147483647', FB_SERIALIZE_HACK_ARRAYS, $list,
          0x7fffffff),
    tuple('vec declaring 16777216', FB_SERIALIZE_HACK_ARRAYS, $list,
          16777216),
    tuple('keyset declaring 16777216', FB_SERIALIZE_HACK_ARRAYS_AND_KEYSETS,
          $set, 16777216),
    tuple('dict declaring 16777216', 0, $list, 16777216),
  ];
  foreach ($cases as list($what, $options, $code, $count)) {
    $ok = false;
    $r = fb_unserialize(
      __hhvm_intrinsics\launder_value(declared($code, $count)),
      inout $ok,
      $options,
    );
    show($what, $r, $ok);
  }

  // Negative and out-of-range counts. A 32-bit -1 is 0xFFFFFFFF on the wire;
  // each container also holds one element, so the decode has to insert into
  // whatever was reserved.
  $neg = 0xFFFFFFFF;
  $one = chr(6).pack('N', 7);
  $more = vec[
    tuple('vec declaring -1 with one element', FB_SERIALIZE_HACK_ARRAYS,
          chr($list).chr(6).pack('N', $neg).$one.chr(1)),
    tuple('keyset declaring -1 with one element',
          FB_SERIALIZE_HACK_ARRAYS_AND_KEYSETS,
          chr($set).chr(6).pack('N', $neg).$one.chr(1)),
    tuple('dict declaring -1 with one element', 0,
          chr($list).chr(6).pack('N', $neg).$one.chr(1)),
    tuple('vec declaring INT64_MIN', FB_SERIALIZE_HACK_ARRAYS,
          chr($list).chr(8).pack('J', PHP_INT_MIN).chr(1)),
    tuple('vec declaring 4294967295 as a 64-bit count',
          FB_SERIALIZE_HACK_ARRAYS,
          chr($list).chr(8).pack('J', 0xFFFFFFFF).chr(1)),
  ];
  foreach ($more as list($what, $options, $input)) {
    $ok = false;
    $r = fb_unserialize(
      __hhvm_intrinsics\launder_value($input),
      inout $ok,
      $options,
    );
    show($what, $r, $ok);
  }

  // Containers larger than any initial reservation still decode whole.
  $n = 20000;
  $v = vec[];
  $k = keyset[];
  for ($i = 0; $i < $n; $i++) {
    $v[] = $i;
    $k[] = $i;
  }

  $s = fb_serialize($v, FB_SERIALIZE_HACK_ARRAYS);
  $ok = false;
  $back = fb_unserialize($s, inout $ok, FB_SERIALIZE_HACK_ARRAYS);
  echo 'vec of ', $n, ' as a list: ', ord($s[0]) === $list ? 'yes' : 'no',
    ', round trip ok=', $ok ? 'true' : 'false', ' equal=',
    $back === $v ? 'true' : 'false', "\n";

  $s = fb_serialize($k, FB_SERIALIZE_HACK_ARRAYS_AND_KEYSETS);
  $ok = false;
  $back = fb_unserialize($s, inout $ok, FB_SERIALIZE_HACK_ARRAYS_AND_KEYSETS);
  echo 'keyset of ', $n, ' as a set: ', ord($s[0]) === $set ? 'yes' : 'no',
    ', round trip ok=', $ok ? 'true' : 'false', ' equal=',
    $back === $k ? 'true' : 'false', "\n";

  $ok = false;
  $back = fb_unserialize(fb_serialize($v, FB_SERIALIZE_HACK_ARRAYS),
                         inout $ok, 0);
  echo 'vec of ', $n, ' read as a dict: ok=', $ok ? 'true' : 'false',
    ' count=', count($back as Container<_>), ' last=',
    ($back as KeyedContainer<_, _>)[$n - 1], "\n";
}
