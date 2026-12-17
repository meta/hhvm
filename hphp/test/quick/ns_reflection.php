<?hh
namespace A\B;

class Foo { }
<<__EntryPoint>> function main(): void {
$function = new \ReflectionClass(\stdClass::class);

\var_dump($function->inNamespace());
\var_dump($function->getName());
\var_dump($function->getNamespaceName());
\var_dump($function->getShortName());

$function = new \ReflectionClass(\A\B\Foo::class);

\var_dump($function->inNamespace());
\var_dump($function->getName());
\var_dump($function->getNamespaceName());
\var_dump($function->getShortName());
}
