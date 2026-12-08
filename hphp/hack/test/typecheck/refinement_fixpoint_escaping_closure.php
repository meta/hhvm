<?hh
interface BuilderForRecursiveClosure {
  abstract const type TID as arraykey;
  abstract const type TSelf as BuilderForRecursiveClosure with {
    type TSelf = this::TSelf;
    type TID = this::TID;
  };
  public function next(): this::TSelf;
  public function save(): Awaitable<void>;
  public function consume(this::TSelf $value): void;
  public function getID(): this::TID;
}
function make_recursive_closure_builder(): BuilderForRecursiveClosure {
  throw new Exception();
}

async function use_fresh_recursive_closure(): Awaitable<void> {
  $create = () ==> make_recursive_closure_builder()->next()->next();
  await $create()->save();
}

async function use_recursive_closure(): Awaitable<void> {
  $before = make_recursive_closure_builder()->next();
  await $before->save();
  $create = ($_id) ==> make_recursive_closure_builder()->next();
  await $create(1)->next()->save();
}

function preserve_captured_recursive_receiver(
  BuilderForRecursiveClosure $builder,
): void {
  $next = () ==> $builder->next()->next();
  $builder->consume($next());
}

function use_recursive_closure_id(BuilderForRecursiveClosure $builder): arraykey {
  $builder->next();
  $make = (BuilderForRecursiveClosure $local) ==> $local->next();
  return $make($builder)->getID();
}

interface RecursiveClosureBox<+T> {
  public function get(): T;
}

interface NestedRecursiveClosureBuilder {
  abstract const type TSelf as NestedRecursiveClosureBuilder with {
    type TSelf = this::TSelf;
    type TPayload = RecursiveClosureBox<this::TSelf>;
  };
  abstract const type TPayload as RecursiveClosureBox<NestedRecursiveClosureBuilder>;
  public function next(): this::TSelf;
  public function payload(): this::TPayload;
  public function save(): void;
}

function use_nested_recursive_closure(
  NestedRecursiveClosureBuilder $builder,
): void {
  $builder->next();
  $make = (NestedRecursiveClosureBuilder $local) ==> $local->next();
  $make($builder)->payload()->get()->save();
}

interface NullableRecursiveClosureBuilder {
  abstract const type TSelf as ?NullableRecursiveClosureBuilder with {
    type TSelf = this::TSelf;
  };
  public function next(): this::TSelf;
  public function save(): void;
}

function use_nullable_recursive_closure(
  NullableRecursiveClosureBuilder $builder,
): void {
  $builder->next();
  $make = (NullableRecursiveClosureBuilder $local) ==> $local->next();
  $first = $make($builder);
  if ($first !== null) {
    $second = $first->next();
    if ($second !== null) {
      $second->save();
    }
  }
}
