/*
   +----------------------------------------------------------------------+
   | HipHop for PHP                                                       |
   +----------------------------------------------------------------------+
   | Copyright (c) 2010-present Facebook, Inc. (http://www.facebook.com)  |
   +----------------------------------------------------------------------+
   | This source file is subject to version 3.01 of the PHP license,      |
   | that is bundled with this package in the file LICENSE, and is        |
   | available through the world-wide-web at the following url:           |
   | http://www.php.net/license/3_01.txt                                  |
   | If you did not receive a copy of the PHP license and are unable to   |
   | obtain it through the world-wide-web, please send a note to          |
   | license@php.net so we can mail you a copy immediately.               |
   +----------------------------------------------------------------------+
*/

#include "hphp/util/coro.h"

#include <folly/executors/GlobalExecutor.h>

#include <gtest/gtest.h>

namespace HPHP {

using namespace std::chrono_literals;
namespace coro = folly::coro;

namespace {

struct Error {};

bool always_true() {
  return std::chrono::steady_clock::now().time_since_epoch().count() > 0;
}

coro::movable_task<int> make_task(int x) {
  co_return x;
}

coro::movable_task<int> make_task_throws(int x) {
  if (always_true()) throw Error{};
  co_return x;
}

coro::movable_task<std::string> make_task(std::string x) {
  co_return x;
}

coro::movable_task<void> make_task() {
  co_return;
}

coro::movable_task<void> make_task_throws() {
  if (always_true()) throw Error{};
  co_return;
}

struct C {
  C() = default;
  C(const C&) = delete;
  C(C&&) = default;
  C& operator=(const C&) = delete;
  C& operator=(C&&) = default;
  int m_int{0};
};

coro::movable_task<C> make_task_move(int x) {
  C c;
  c.m_int = x;
  co_return c;
}

}

TEST(Coro, AsyncValue) {
  CoroAsyncValue<int> a1{
    [] () -> coro::movable_task<int> {
      co_await coro::sleep(250ms);
      co_return co_await make_task(123);
    },
    folly::getGlobalCPUExecutor()
  };
  coro::movable_task<const int*> t1 = *a1;
  EXPECT_EQ(*coro::blockingWait(std::move(t1)), 123);

  CoroAsyncValue<int> a2{
    [] () -> coro::movable_task<int> {
      co_await coro::sleep(250ms);
      co_return co_await make_task(456);
    },
    folly::getGlobalCPUExecutor()
  };
  coro::movable_task<int> t2 = a2.getCopy();
  EXPECT_EQ(coro::blockingWait(std::move(t2)), 456);

  CoroAsyncValue<C> a3{
    [] () -> coro::movable_task<C> {
      co_await coro::sleep(250ms);
      co_return co_await make_task_move(605);
    },
    folly::getGlobalCPUExecutor()
  };
  coro::movable_task<const C*> t3 = *a3;
  const C* c1 = coro::blockingWait(std::move(t3));
  EXPECT_EQ(c1->m_int, 605);

  CoroAsyncValue<int> a4{
    [] () -> coro::movable_task<int> {
      co_await coro::sleep(250ms);
      co_return co_await make_task_throws(1);
    },
    folly::getGlobalCPUExecutor()
  };

  try {
    coro::movable_task<const int*> t = *a4;
    coro::blockingWait(std::move(t));
    ADD_FAILURE();
  } catch (const Error&) {
    SUCCEED();
  }

  CoroAsyncValue<int> a5{
    [] () -> coro::movable_task<int> {
      co_await coro::sleep(250ms);
      co_return co_await make_task_throws(1);
    },
    folly::getGlobalCPUExecutor()
  };

  try {
    coro::movable_task<int> t = a5.getCopy();
    coro::blockingWait(std::move(t));
    ADD_FAILURE();
  } catch (const Error&) {
    SUCCEED();
  }
}

TEST(Coro, AsyncMap) {
  CoroAsyncMap<std::string, int> map;
  coro::movable_task<int> t1 = map.get(
    "123",
    [&] {
      return [] () -> coro::movable_task<int> {
        co_await coro::sleep(250ms);
        co_return co_await make_task(123);
      };
    },
    folly::getGlobalCPUExecutor()
  );
  EXPECT_EQ(coro::blockingWait(std::move(t1)), 123);

  coro::movable_task<int> t2 = map.get(
    "123",
    [&] {
      return [] () -> coro::movable_task<int> {
        ADD_FAILURE();
        co_return co_await make_task(456);
      };
    },
    folly::getGlobalCPUExecutor()
  );
  EXPECT_EQ(coro::blockingWait(std::move(t2)), 123);

  coro::movable_task<int> t3 = map.get(
    "456",
    [&] {
      return [] () -> coro::movable_task<int> {
        co_await coro::sleep(250ms);
        co_return co_await make_task(456);
      };
    },
    folly::getGlobalCPUExecutor()
  );
  EXPECT_EQ(coro::blockingWait(std::move(t3)), 456);

  try {
    coro::movable_task<int> t4 = map.get(
      "789",
      [&] {
        return [] () -> coro::movable_task<int> {
          co_await coro::sleep(250ms);
          co_return co_await make_task_throws(789);
        };
      },
      folly::getGlobalCPUExecutor()
    );
    coro::blockingWait(std::move(t4));
    ADD_FAILURE();
  } catch (const Error&) {
    SUCCEED();
  }

  try {
    coro::movable_task<int> t5 = map.get(
      "789",
      [&] {
        return [] () -> coro::movable_task<int> {
          ADD_FAILURE();
          co_return co_await make_task(789);
        };
      },
      folly::getGlobalCPUExecutor()
    );
    coro::blockingWait(std::move(t5));
    ADD_FAILURE();
  } catch (const Error&) {
    SUCCEED();
  }
}

TEST(Coro, TicketExecutor) {
  TicketExecutor exec{
    "coro-gtest",
    0, 0,
    [] {},
    [] {},
    24h
  };
  EXPECT_EQ(exec.numThreads(), 0);

  std::vector<int> order;
  auto const async = [&] (int i1, int i2) -> coro::movable_task<void> {
    co_await coro::co_reschedule_on_current_executor;
    order.emplace_back(i1);
    co_await coro::co_reschedule_on_current_executor;
    order.emplace_back(i2);
    co_return;
  };

  auto a1 =co_withExecutor(exec.sticky(),  async(1, 10));
  auto a2 =co_withExecutor(exec.sticky(),  async(2, 20));
  auto a3 =co_withExecutor(exec.sticky(),  async(3, 30));
  auto a4 =co_withExecutor(exec.sticky(),  async(4, 40));

  EXPECT_EQ(exec.getPendingTaskCount(), 0);

  coro::AsyncScope scope;
  scope.add(std::move(a4));
  scope.add(std::move(a3));
  scope.add(std::move(a2));
  scope.add(std::move(a1));

  EXPECT_EQ(exec.getPendingTaskCount(), 4);

  exec.setNumThreads(1);
  EXPECT_EQ(exec.numThreads(), 1);
  coro::blockingWait(scope.joinAsync());

  EXPECT_EQ(exec.getPendingTaskCount(), 0);

  const std::vector<int> expected{1, 10, 2, 20, 3, 30, 4, 40};
  EXPECT_EQ(order, expected);
}

TEST(Coro, Latch) {
  CoroLatch latch1{3};
  CoroLatch latch2{1};

  std::atomic<int> sum{0};
  auto const worker = [&] (int x) -> coro::movable_task<void> {
    co_await coro::co_reschedule_on_current_executor;
    sum += x;
    latch1.count_down();
    co_await latch2.wait();
    sum += x;
    co_return;
  };

  coro::AsyncScope scope;
  scope.add(co_withExecutor(folly::getGlobalCPUExecutor(), worker(101)));
  scope.add(co_withExecutor(folly::getGlobalCPUExecutor(), worker(50)));
  scope.add(co_withExecutor(folly::getGlobalCPUExecutor(), worker(60)));

  coro::blockingWait(latch1.wait());
  EXPECT_EQ(sum, 211);
  latch2.count_down();
  coro::blockingWait(scope.joinAsync());
  EXPECT_EQ(sum, 422);
}

}
