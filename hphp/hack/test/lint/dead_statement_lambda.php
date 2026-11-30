<?hh
// Copyright 2004-present Facebook. All Rights Reserved.

final class TestUnreachableCodeInLambdas {
  public function testLambda(): (function(?string): bool) {
    return (?string $s) ==> {
      return $s === null;
      return $s === ''; // unreachable
    };
  }

  public function testClosure(): (function(?string): bool) {
    return function(?string $s): bool {
      return $s === null;
      return $s === ''; // unreachable
    };
  }

  public function testNestedLambda(): (function(): (function(): int)) {
    return () ==> {
      return () ==> {
        throw new Exception('nested');
        return 1; // unreachable
      };
      echo 'unreachable';
    };
  }

  public function testReachableLambda(): (function(?string): bool) {
    return (?string $s) ==> {
      if ($s === null) {
        return true;
      }
      return $s === '';
    };
  }

  public function testExpressionBody(): (function(int): int) {
    return (int $x) ==> $x + 1;
  }
}

function test_lambda_in_function(): (function(): void) {
  return () ==> {
    return;
    echo 'unreachable';
  };
}

async function test_async_block(): Awaitable<int> {
  return await async {
    return 1;
    return 2;
  };
}

function test_generator_idiom(): (function(): Generator<int, int, void>) {
  // A dead yield that makes the lambda a generator is reported, as it is in a
  // method body.
  return () ==> {
    throw new Exception('not implemented');
    yield 1;
  };
}

function test_function_and_lambda(): (function(): int) {
  $f = () ==> {
    return 1;
    return 2;
  };
  return $f;
  return $f;
}

function test_expression_tree(): void {
  // Expression tree literals, splices included, are skipped.
  $_ = ExampleDsl`() ==> {
    $x = ${(() ==> { return 1; return 2; })()};
    return $x;
  }`;
  $_ = () ==> {
    return 1;
    return 2; // unreachable
  };
}
