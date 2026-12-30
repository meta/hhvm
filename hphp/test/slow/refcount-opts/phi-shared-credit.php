<?hh

// A value that reaches a DefLabel under two phi names must not keep exclusive
// credit in either one. Here the parameter coercion for my_len() yields both
// the coerced string and the original element, so the second $m[0] read is
// rewritten to the phi of the first. Passing one name to a non-inlined callee
// must also drop the other's lower bound, or refcount-opts sinks the second
// read's IncRef past the DecRef that frees $m (and the string with it).

<<__NeverInline>>
function my_len(string $s): int {
  return strlen($s);
}

<<__NeverInline>>
function make_dict(string $s, inout dict<int, string> $m): bool {
  if ($s === '') return false;
  $m = dict[0 => substr($s, 0, 7)];
  return true;
}

function repro(vec<string> $items): void {
  foreach ($items as $s) {
    $m = dict[];
    if (make_dict($s, inout $m)) {
      $a = my_len($m[0]);
      $b = my_len($m[0]);
      if ($a !== $b) {
        throw new Exception("mismatch: first=$a second=$b");
      }
    }
  }
}

<<__EntryPoint>>
function main(): void {
  for ($i = 0; $i < 100; $i++) {
    repro(vec["http://example.com/$i"]);
  }
  echo "OK\n";
}
