<?hh

class C{
}
function f1(?string $x = null) :mixed{
$y = (string) $x;
 var_dump($y);
 return $y;
 }
function f2(?AnyArray $x = null) :mixed{
 $y = $x !== null ? darray($x) : dict[];
 var_dump($y);
 return $y;
 }
function f4(?int $x = null) :mixed{
$y = (int) $x;
 var_dump($y);
 return $y;
 }
function f5(?bool $x = null) :mixed{
$y = (bool) $x;
 var_dump($y);
 return $y;
 }
function f6(?float $x = null) :mixed{
$y = (float)$x;
 var_dump($y);
 return $y;
 }

<<__EntryPoint>>
function main_2191() :mixed{
var_dump(f1());
 var_dump(f2());

var_dump(f4());
 var_dump(f5());
 var_dump(f6());
var_dump(f1(null));
 var_dump(f2(null));
var_dump(f4(null));
 var_dump(f5(null));
 var_dump(f6(null));
}
