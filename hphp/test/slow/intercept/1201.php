<?hh

// Make sure that we can tell which class was called for intercepted static
// methods

class A {
  public static function foo() :mixed{
    echo 'foo called';
  }
}

class B extends A {
 }


<<__EntryPoint>>
function main_1201() :mixed{
fb_intercept2('A::foo', function($_1, $called_on, inout $_3) {
  var_dump($called_on);
  return shape('value' => null);
}
);

A::foo();
B::foo();

// Trigger the intercept handler through invokeFunc, with B as the called class.
(new ReflectionMethod(B::class, 'foo'))->invoke(null);
}
