<?hh


<<__EntryPoint>>
function main_array_slice() :mixed{
$input = vec["a", "b", "c", "d", "e"];

var_dump(array_slice($input, 2));
var_dump(array_slice($input, 2, null));
var_dump(array_slice($input, -2, 1));
var_dump(array_slice($input, 0, 3));
var_dump(array_slice($input, 0, 5));

// note the differences in the array keys
var_dump(array_slice($input, 2, -1));
var_dump(array_slice($input, 2, -1, true));

var_dump(array_slice(vec["a", "b", "c"], 1, 2, true));
var_dump(array_slice(vec["a", "b", "c"], 1, 2, false));
$a = dict["a" => "g", 0 => "a", 1 => "b", 2 => "c"];
unset($a['a']);
var_dump(array_slice($a, 1, 2, true));
var_dump(array_slice($a, 1, 2, false));

$a = dict["a" => 123, 0 => "a", 1 => "b", 2 => "c"];
unset($a['a']);
var_dump(array_slice($a, 1, 2, true));
var_dump(array_slice($a, 1, 2, false));

var_dump(array_slice(vec[123, "b", "c"], 1, 2, true));

var_dump(array_slice(vec[123, "b", "c"], 1, 2, false));

var_dump(array_slice(dict[12 => 1, 6 => 2], 0, 2, true));
var_dump(array_slice(dict[12 => 1, 6 => 2], 0, 2, false));

// Slicing a packed container at a large offset must return the elements
// starting at that offset, with and without preserved keys.
$big = vec[];
for ($i = 0; $i < 100000; $i++) {
  $big[] = $i;
}
var_dump(array_slice($big, 99995));
var_dump(array_slice($big, 99995, null, true));
var_dump(array_slice($big, 99998, 10));
var_dump(array_slice($big, -3, 2));
var_dump(array_slice($big, 100000));
var_dump(array_slice($big, 99999, 0));

$words = vec[];
for ($i = 0; $i < 10000; $i++) {
  $words[] = "w".$i;
}
var_dump(array_slice($words, 9997, 2, true));
}
