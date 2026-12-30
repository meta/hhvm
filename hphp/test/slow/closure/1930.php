<?hh


<<__EntryPoint>>
function main_1930() :mixed{
$v=5;
(function() use($v)   {
 echo $v;
 })();
$f = function() use($v) {
 echo $v;
 }
;
$f();
$f(vec[]);
}
