<?hh
<<file: __EnableUnstableFeatures('named_parameters')>>

async function target(named mixed $arg): Awaitable<void> {
  throw new Exception('interception failed');
}

async function replacement(named mixed $arg): Awaitable<void> {
  throw new Exception('expected');
}

function handler($name, $obj, inout $args, $named): mixed {
  return shape('value' => hphp_invoke_callable_named_args(
    replacement<>,
    $args,
    $named,
  ));
}

async function wrapper(): Awaitable<void> {
  await target(arg=() ==> 42);
}

<<__EntryPoint>>
function main(): void {
  fb_intercept2_named_args('target', handler<>);
  // The exception trace retains the handler's named-argument dict.
  for ($i = 0; $i < 5; ++$i) {
    try {
      HH\Asio\join(wrapper());
    } catch (Exception $e) {
      echo $e->getMessage()."\n";
    }
  }
  echo "done\n";
}
