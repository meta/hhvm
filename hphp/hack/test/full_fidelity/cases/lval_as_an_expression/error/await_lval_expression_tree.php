<?hh
<<file:__EnableUnstableFeatures('expression_trees', 'await_in_splice')>>

async function quoted_branches(int $x): Awaitable<void> {
  ExampleDsl`{
    if (${await bool_tree()}) {
      ${int_tree(inout $x)};
    }
  }`;
}
