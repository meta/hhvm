/*
   +----------------------------------------------------------------------+
   | HipHop for PHP                                                       |
   +----------------------------------------------------------------------+
   | Copyright (c) 2010-present Facebook, Inc. (http://www.facebook.com)  |
   +----------------------------------------------------------------------+
   | This source path is subject to version 3.01 of the PHP license,      |
   | that is bundled with this package in the path LICENSE, and is        |
   | available through the world-wide-web at the following url:           |
   | http://www.php.net/license/3_01.txt                                  |
   | If you did not receive a copy of the PHP license and are unable to   |
   | obtain it through the world-wide-web, please send a note to          |
   | license@php.net so we can mail you a copy immediately.               |
   +----------------------------------------------------------------------+
*/

#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>

#include <folly/ScopeGuard.h>
#include <folly/futures/Future.h>
#include <folly/portability/GMock.h>
#include <folly/portability/GTest.h>
#include <folly/testing/TestUtil.h>

#include "hphp/runtime/ext/facts/facts-store.h"
#include "hphp/runtime/ext/facts/sqlite-autoload-db.h"
#include "hphp/runtime/ext/facts/sqlite-key.h"
#include "hphp/runtime/ext/facts/watcher.h"
#include "hphp/util/configs/autoload.h"

namespace HPHP::Facts {
namespace {

struct MockWatcher : Watcher {
  MOCK_METHOD(folly::SemiFuture<Delta>, getChanges, (Clock), (override));
  MOCK_METHOD(
      std::unique_ptr<Subscription>,
      subscribe,
      (std::function<void(Delta&&)>),
      (override));
};

// Poll `done` until it returns true, for up to 10 seconds.
template <typename Done>
bool eventually(Done done) {
  auto const deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!done()) {
    if (std::chrono::steady_clock::now() > deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return true;
}

struct FakeSubscription final : Watcher::Subscription {
  explicit FakeSubscription(bool& released) : m_released{released} {}
  ~FakeSubscription() override {
    m_released = true;
  }
  bool& m_released;
};

TEST(FactsStoreTest, EmptyUpdatesAdvanceAndPersistClock) {
  folly::test::TemporaryDirectory temp{"facts-clock"};
  const std::filesystem::path root{temp.path().native()};
  const auto key = SQLiteKey::readWriteCreate(
      root / "autoload.sqlite", static_cast<::gid_t>(-1), 0644);
  const auto openDb = [key]() -> std::shared_ptr<AutoloadDB> {
    return SQLiteAutoloadDB::get(key);
  };

  const Clock first{.m_clock = "1"};
  const Clock second{.m_clock = "2"};
  const Clock third{.m_clock = "3"};
  {
    auto db = openDb();
    db->insertClock(first);
    db->commit();
  }

  auto watcher = std::make_shared<testing::StrictMock<MockWatcher>>();
  testing::InSequence sequence;
  EXPECT_CALL(*watcher, getChanges(first)).WillOnce([&](Clock since) {
    return folly::makeSemiFuture(Watcher::Delta{
        .m_lastClock = std::move(since), .m_newClock = second});
  });
  EXPECT_CALL(*watcher, getChanges(second)).WillOnce([&](Clock since) {
    return folly::makeSemiFuture(Watcher::Delta{
        .m_lastClock = std::move(since), .m_newClock = third});
  });
  EXPECT_CALL(*watcher, getChanges(third)).WillOnce([&](Clock since) {
    return folly::makeSemiFuture(Watcher::Delta{
        .m_lastClock = std::move(since), .m_newClock = third});
  });

  auto store = make_watcher_facts(root, openDb, watcher, false, {}, {}, {});
  ASSERT_NO_THROW(store->ensureUpdated());
  ASSERT_NO_THROW(store->ensureUpdated());
  store.reset();

  store = make_watcher_facts(root, openDb, watcher, false, {}, {}, {});
  ASSERT_NO_THROW(store->ensureUpdated());
}

TEST(FactsStoreTest, ResetsAfterAnotherProcessWritesTheDBFirst) {
  folly::test::TemporaryDirectory temp{"facts-stale"};
  const std::filesystem::path root{temp.path().native()};
  const auto key = SQLiteKey::readWriteCreate(
      root / "autoload.sqlite", static_cast<::gid_t>(-1), 0644);
  const auto openDb = [key]() -> std::shared_ptr<AutoloadDB> {
    return SQLiteAutoloadDB::get(key);
  };
  const auto dbClock = [&] { return openDb()->getClock(); };
  const auto setDbClock = [&](const Clock& clock) {
    auto db = openDb();
    db->insertClock(clock);
    db->commit();
  };

  auto const oldRollback = Cfg::Autoload::DBRollbackFailedUpdates;
  Cfg::Autoload::DBRollbackFailedUpdates = true;
  SCOPE_EXIT {
    Cfg::Autoload::DBRollbackFailedUpdates = oldRollback;
  };

  setDbClock(Clock{.m_clock = "0"});

  // Each query moves the clock forward by one, with no files changed.
  std::atomic<int> next = 1;
  auto watcher = std::make_shared<testing::NiceMock<MockWatcher>>();
  ON_CALL(*watcher, getChanges).WillByDefault([&](Clock since) {
    return folly::makeSemiFuture(Watcher::Delta{
        .m_lastClock = std::move(since),
        .m_newClock = Clock{.m_clock = std::to_string(next++)}});
  });
  auto store = make_watcher_facts(root, openDb, watcher, false, {}, {}, {});

  ASSERT_NO_THROW(store->ensureUpdated());
  ASSERT_TRUE(eventually([&] { return dbClock().m_clock == "1"; }));

  // Another process writes the DB first, so the store's next DB write fails
  // its clock check. The store writes the DB again only once it has reset.
  const Clock other{.m_clock = "other"};
  setDbClock(other);
  EXPECT_TRUE(eventually([&] {
    store->ensureUpdated();
    return dbClock() != other;
  }));
}

TEST(FactsStoreTest, SubscriptionNotificationAfterCloseIsIgnored) {
  folly::test::TemporaryDirectory temp{"facts-close"};
  const std::filesystem::path root{temp.path().native()};
  const auto key = SQLiteKey::readWriteCreate(
      root / "autoload.sqlite", static_cast<::gid_t>(-1), 0644);
  const auto openDb = [key]() -> std::shared_ptr<AutoloadDB> {
    return SQLiteAutoloadDB::get(key);
  };

  auto watcher = std::make_shared<testing::StrictMock<MockWatcher>>();
  std::function<void(Watcher::Delta&&)> notify;
  EXPECT_CALL(*watcher, subscribe)
      .WillOnce([&](std::function<void(Watcher::Delta&&)> callback) {
        notify = std::move(callback);
        return std::unique_ptr<Watcher::Subscription>{};
      });

  auto store = make_watcher_facts(root, openDb, watcher, true, {}, {}, {});
  store->close();

  EXPECT_NO_THROW(notify(Watcher::Delta{}));
}

TEST(FactsStoreTest, CloseReleasesSubscription) {
  folly::test::TemporaryDirectory temp{"facts-close"};
  const std::filesystem::path root{temp.path().native()};
  const auto key = SQLiteKey::readWriteCreate(
      root / "autoload.sqlite", static_cast<::gid_t>(-1), 0644);
  const auto openDb = [key]() -> std::shared_ptr<AutoloadDB> {
    return SQLiteAutoloadDB::get(key);
  };

  bool released = false;
  auto watcher = std::make_shared<testing::StrictMock<MockWatcher>>();
  EXPECT_CALL(*watcher, subscribe).WillOnce([&](auto&&) {
    return std::make_unique<FakeSubscription>(released);
  });

  auto store = make_watcher_facts(root, openDb, watcher, true, {}, {}, {});
  EXPECT_FALSE(released);
  store->close();
  EXPECT_TRUE(released);
}

} // namespace
} // namespace HPHP::Facts
