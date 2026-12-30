<?hh

namespace {
  <<__DynamicallyCallable>> function foo() :mixed{
    \var_dump(__NAMESPACE__);
  }
}
namespace B {
  <<__DynamicallyCallable>> function foo() :mixed{
    \var_dump(__NAMESPACE__);
  }
}
namespace B {
  <<__EntryPoint>> function main(): void {
    \HH\dynamic_fun('foo')();
  }
}
