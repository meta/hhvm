<?hh

interface ItemForLiveLocalCleanup {
  public function getID(): int;
}

interface SourceForLiveLocalCleanup {
  abstract const type TItem as ItemForLiveLocalCleanup;
  public function getItem(): this::TItem;
  public function consume(this::TItem $item): void;
}

function make_source_for_live_local_cleanup(): SourceForLiveLocalCleanup {
  throw new Exception('stub');
}

function consume_item_for_live_local_cleanup(
  ItemForLiveLocalCleanup $item,
): void {}

function preserve_assigned_local(): int {
  $source = make_source_for_live_local_cleanup();
  $item = $source->getItem();
  consume_item_for_live_local_cleanup($item);
  $source->consume($item);
  return $item->getID();
}

function preserve_items_in_container(): vec<int> {
  $source = make_source_for_live_local_cleanup();
  $items = vec[$source->getItem()];
  consume_item_for_live_local_cleanup($source->getItem());
  $ids = vec[];
  foreach ($items as $item) {
    $source->consume($item);
    $ids[] = $item->getID();
  }
  return $ids;
}

async function preserve_local_across_await(): Awaitable<int> {
  $source = make_source_for_live_local_cleanup();
  $item = $source->getItem();
  consume_item_for_live_local_cleanup($item);
  await async {};
  $source->consume($item);
  return $item->getID();
}

function preserve_local_in_closure(): (function(): int) {
  $source = make_source_for_live_local_cleanup();
  $item = $source->getItem();
  $get_id = () ==> $item->getID();
  consume_item_for_live_local_cleanup($item);
  return $get_id;
}

function reject_item_from_other_source(
  SourceForLiveLocalCleanup $source,
  SourceForLiveLocalCleanup $other,
): void {
  $item = $source->getItem();
  consume_item_for_live_local_cleanup($item);
  $other->consume($item);
}
