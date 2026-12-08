<?hh

interface ItemForOlderReceiverCleanup {
  public function getID(): int;
}

interface SourceForOlderReceiverCleanup {
  abstract const type TItem as ItemForOlderReceiverCleanup;
  public function getItem(): this::TItem;
}

function make_source_for_older_receiver_cleanup(): SourceForOlderReceiverCleanup {
  throw new Exception('stub');
}

final class EntityForOlderReceiverCleanup {}

interface BuilderForOlderReceiverCleanup {
  abstract const type TChainableBuilder as BuilderForOlderReceiverCleanup with {
    type TChainableBuilder = this::TChainableBuilder;
  };

  public function set(int $value): this::TChainableBuilder;
  public function genSave(): Awaitable<EntityForOlderReceiverCleanup>;
}

async function gen_builder_for_older_receiver_cleanup(
): Awaitable<BuilderForOlderReceiverCleanup> {
  throw new Exception('stub');
}

async function gen_fixtures_with_older_receivers(): Awaitable<int> {
  $source = make_source_for_older_receiver_cleanup();
  $live_item = $source->getItem();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  $builder = await gen_builder_for_older_receiver_cleanup();
  $builder->set(1)->set(2)->set(3);
  await $builder->genSave();
  return $live_item->getID();
}

async function gen_fixtures_with_concurrent_older_receivers(): Awaitable<void> {
  $one = await gen_builder_for_older_receiver_cleanup();
  $two = await gen_builder_for_older_receiver_cleanup();
  concurrent {
    await $one->set(1)->set(2)->genSave();
    await $two->set(1)->set(2)->genSave();
  }
}
