<?hh

function apc_fetch_null<T>(string $key): ?T {
  $success = false;
  $ret = apc_fetch($key, inout $success);
  return $success ? $ret : null;
}

function makestring(string $str): string {
  return $str.__hhvm_intrinsics\launder_value('val');
}

async function test(string $prefix, int $times): Awaitable<vec<string>> {
  $results = vec[];

  switch ($times) {
    case 0:
      // max_ttl = 0 (unlimited), bump_ttl = 6s
      apc_store($prefix.'keep', makestring('keep'), 0, 6);
      apc_store($prefix.'idle', makestring('idle'), 0, 6);
      apc_add($prefix.'addkeep', makestring('addkeep'), 0, 6);
      $results[] = $prefix.'keep: '.(string)apc_fetch_null($prefix.'keep');
      $results[] = $prefix.'idle: '.(string)apc_fetch_null($prefix.'idle');
      $results[] = $prefix.'addkeep: '.(string)apc_fetch_null($prefix.'addkeep');
      await SleepWaitHandle::create(4000000);
      break;
    case 1:
      // At t ~ 4s (diff <= bump_ttl / 2 = 3s), reading bumps expireTime to t + 6s (10s)
      $results[] = $prefix.'keep: '.(string)apc_fetch_null($prefix.'keep');
      $results[] = $prefix.'addkeep: '.(string)apc_fetch_null($prefix.'addkeep');
      await SleepWaitHandle::create(4000000);
      break;
    case 2:
      // At t ~ 8s (> initial 6s bump_ttl): 'keep' and 'addkeep' survived via bump; 'idle' expired
      $results[] = $prefix.'keep: '.(string)apc_fetch_null($prefix.'keep');
      $results[] = $prefix.'idle: '.(string)apc_fetch_null($prefix.'idle');
      $results[] = $prefix.'addkeep: '.(string)apc_fetch_null($prefix.'addkeep');
      break;
    default:
      throw new Exception('Unexpected iteration '.$times);
  }

  return $results;
}

<<__EntryPoint>>
async function main(): Awaitable<void> {
  $count = apc_fetch_null('times') ?? 0;
  concurrent {
    $nothot = await test('nothot:', $count);
    $hot = await test('hot:', $count);
  }
  var_dump($nothot);
  var_dump($hot);
  apc_store('times', $count + 1);
}
