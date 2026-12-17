<?hh

class Herp {
  function derp($derp = vec[1,2,3]) :mixed{}
}


<<__EntryPoint>>
function main_whitespace_reflectionmethod_arraydefault() :mixed{
  var_dump((new ReflectionClass(Herp::class))->__toString());
}
