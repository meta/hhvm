<?hh

interface BuilderForSeparateRecursiveReceivers {
  abstract const type TSelf as BuilderForSeparateRecursiveReceivers with {
    type TSelf = this::TSelf;
  };
  public function next(): this::TSelf;
  public function consume(this::TSelf $value): void;
}

function preserve_each_recursive_receiver(
  BuilderForSeparateRecursiveReceivers $one,
  BuilderForSeparateRecursiveReceivers $two,
): void {
  $first = $one->next()->next();
  $second = $two->next()->next();
  $one->consume($first);
  $two->consume($second);
}

abstract class HolderForSeparateRecursiveReceivers {
  abstract const type TBuilder as BuilderForSeparateRecursiveReceivers;

  public function preserve_generic_and_expression_receivers(
    this::TBuilder $generic,
    BuilderForSeparateRecursiveReceivers $expression,
  ): void {
    $from_expression = $expression->next()->next();
    $from_generic = $generic->next()->next();
    $expression->consume($from_expression);
    $generic->consume($from_generic);
  }
}

interface BuilderWithAdditionalRecursiveRefinement {
  abstract const type TID as arraykey;
  abstract const type TSelf as BuilderWithAdditionalRecursiveRefinement with {
    type TSelf = this::TSelf;
    type TID = this::TID;
  };
  public function next(): this::TSelf;
  public function getID(): this::TID;
  public function consumeID(this::TID $value): void;
}

function preserve_other_recursive_refinements(
  BuilderWithAdditionalRecursiveRefinement $builder,
): void {
  $next = $builder->next()->next();
  $builder->consumeID($next->getID());
}

function reject_a_different_recursive_receiver(
  BuilderForSeparateRecursiveReceivers $one,
  BuilderForSeparateRecursiveReceivers $two,
): void {
  $one->consume($two->next());
}

function reject_a_different_refined_id(
  BuilderWithAdditionalRecursiveRefinement $one,
  BuilderWithAdditionalRecursiveRefinement $two,
): void {
  $one->consumeID($two->next()->getID());
}
