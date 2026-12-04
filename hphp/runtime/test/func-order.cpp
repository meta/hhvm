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
   | obtain it through the world-wide-web, please send a note to           |
   | license@php.net so we can mail you a copy immediately.               |
   +----------------------------------------------------------------------+
*/

#include "hphp/runtime/vm/jit/func-order.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "hphp/runtime/base/runtime-option.h"
#include "hphp/runtime/vm/as.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/hhbc.h"
#include "hphp/runtime/vm/jit/prof-data.h"
#include "hphp/runtime/vm/jit/region-selection.h"
#include "hphp/runtime/vm/named-entity.h"
#include "hphp/runtime/vm/unit-emitter.h"
#include "hphp/runtime/vm/unit.h"
#include "hphp/util/configs/jit.h"
#include "hphp/util/sha1.h"

namespace HPHP::jit {
namespace {

constexpr auto kHhas = R"HHAS(
.function N func_order_test_a4c519e7(
  N $x = DV0("""0"""), N $y = DV1("""0+1""")
) {
main:
  Null
  PopC
  Null
  RetC None
DV0:
  Int 0
  PopL $x
DV1:
  Int 0
  Int 1
  Add
  PopL $y
  Enter main
}
)HHAS";

struct DestroyTestUnit {
  void operator()(Unit* unit) const {
    if (!unit) return;
    for (auto const func : unit->funcs()) {
      auto const named = func->getNamedFunc();
      if (named->getCachedFunc() == func) named->setCachedFunc(nullptr);
    }
    unit->startDestroy();
  }
};

struct FunctionProfileTest : testing::Test {
  static void SetUpTestSuite() {
    auto const emitter = assemble_string(
      kHhas,
      "hphp/runtime/test/func-order-test.php",
      SHA1{"a4c519e7a4c519e7a4c519e7a4c519e7a4c519e7"},
      nullptr,
      RepoOptions::defaults().packageInfo(),
      UnitEmitterAttributes::defaults(),
      false
    );
    ASSERT_NE(nullptr, emitter);
    ASSERT_FALSE(emitter->m_fatalUnit);
    s_unit.reset(emitter->create().release());
    ASSERT_NE(nullptr, s_unit);
    ASSERT_EQ(1, s_unit->funcs().size());
    s_func = s_unit->funcs()[0];
    ASSERT_EQ(0, s_func->numRequiredPositionalParams());
    ASSERT_EQ(2, s_func->numPositionalParams());
    s_unit->merge();
  }

  static void TearDownTestSuite() {
    s_func = nullptr;
    s_unit.reset();
  }

  static Func* func() { return s_func; }

  static TransID addProfile(
    ProfData& pd, SrcKey start, int64_t count, uint32_t size
  ) {
    auto region = std::make_shared<RegionDesc>();
    region->addBlock(start, 1, SBInvOffset{0});
    auto const id = pd.allocTransID();
    pd.addTransProfile(id, region, PostConditions{}, size);
    *pd.transCounterAddr(id) = pd.counterDefault() - count;
    return id;
  }

private:
  static inline std::unique_ptr<Unit, DestroyTestUnit> s_unit;
  static inline Func* s_func{nullptr};
};

TEST_F(FunctionProfileTest, ProfilesNonTrivialEntriesAndAllBodySizes) {
  auto const trivial = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  auto const nonTrivial = SrcKey{func(), 1, false, SrcKey::FuncEntryTag{}};
  auto const main = SrcKey{func(), 2, false, SrcKey::FuncEntryTag{}};
  ASSERT_TRUE(trivial.trivialDVFuncEntry());
  ASSERT_TRUE(nonTrivial.nonTrivialFuncEntry());
  ASSERT_TRUE(main.nonTrivialFuncEntry());
  auto offset = instrLen(func()->at(0));
  offset += instrLen(func()->at(offset));
  ASSERT_TRUE(func()->contains(offset));
  ASSERT_FALSE(func()->isEntry(offset));

  ProfData pd;
  pd.resetCounters(2000);
  addProfile(pd, trivial, 100, 10);
  addProfile(pd, nonTrivial, 7, 20);
  addProfile(pd, main, 11, 30);
  auto const continuation = addProfile(
    pd, SrcKey{func(), offset, ResumeMode::None}, 0, 40
  );
  auto const prologue = pd.allocTransID();
  pd.addTransProfPrologue(
    prologue, SrcKey{func(), 2, SrcKey::PrologueTag{}}, 2, 500
  );
  *pd.transCounterAddr(prologue) = pd.counterDefault() - 1500;

  auto const cold = FuncOrder::profileFunction(pd, func());
  EXPECT_EQ(101, cold.size);
  EXPECT_EQ(18, cold.samples);

  // Body sizes include cold translations, but non-entry counts never add heat.
  *pd.transCounterAddr(continuation) = pd.counterDefault() - 1000;
  auto const hot = FuncOrder::profileFunction(pd, func());
  EXPECT_EQ(101, hot.size);
  EXPECT_EQ(18, hot.samples);
}

TEST_F(FunctionProfileTest, Preserves32BitAccumulationAndZeroFloor) {
  ProfData pd;
  pd.resetCounters(int64_t{1} << 33);
  auto const empty = FuncOrder::profileFunction(pd, func());
  EXPECT_EQ(1, empty.size);
  EXPECT_EQ(1, empty.samples);

  auto const main = SrcKey{func(), 2, false, SrcKey::FuncEntryTag{}};
  auto constexpr max = std::numeric_limits<uint32_t>::max();
  addProfile(pd, main, max, max);
  addProfile(pd, main, 1, 8);
  auto const wrapped = FuncOrder::profileFunction(pd, func());
  EXPECT_EQ(8, wrapped.size);
  EXPECT_EQ(1, wrapped.samples);

  // Apply the zero floor only after summing all entry counters.
  addProfile(pd, main, 5, 7);
  auto const nonzero = FuncOrder::profileFunction(pd, func());
  EXPECT_EQ(15, nonzero.size);
  EXPECT_EQ(5, nonzero.samples);
}

struct FunctionOrderTest : testing::TestWithParam<bool> {
  void SetUp() override {
    oldHFSortPlus = std::exchange(Cfg::Jit::PGOHFSortPlus, GetParam());
  }

  void TearDown() override {
    Cfg::Jit::PGOHFSortPlus = oldHFSortPlus;
  }

  bool oldHFSortPlus;
};

TEST_P(FunctionOrderTest, UsesCodeDensity) {
  std::vector<FuncOrder::FunctionProfile> const functions{{2000, 80}, {10, 20}};
  auto const result = FuncOrder::compute(functions, {});

  // HFSortPlus leaves functions without call edges in input order.
  auto const expected = GetParam() ? std::vector<size_t>{0, 1}
                                   : std::vector<size_t>{1, 0};
  EXPECT_EQ(expected, result.order);
  EXPECT_EQ(50, result.baseProfCount);
  EXPECT_EQ((std::vector<uint32_t>{0, 0}), result.targetCounts);
}

TEST_P(FunctionOrderTest, PreservesWideIncomingCounts) {
  constexpr uint32_t size = 1 << 20;
  constexpr uint64_t count = uint64_t{1} << 32;
  auto const result = FuncOrder::compute(
    {{size, 1}, {size, 1}}, {{0, 1, count}}
  );

  // Classic HFSort cannot merge these functions: each fills a whole cluster.
  if (!GetParam()) {
    EXPECT_EQ((std::vector<size_t>{1, 0}), result.order);
  }
  EXPECT_EQ(count / 2, result.baseProfCount);
  EXPECT_EQ((std::vector<uint32_t>{0, 1}), result.targetCounts);
}

TEST_P(FunctionOrderTest, PreservesWideMergedCounts) {
  constexpr uint32_t count = uint32_t{1} << 31;
  auto const result = FuncOrder::compute(
    {{1, count}, {1, count}, {1, 100}}, {{0, 1, count}}
  );

  if (!GetParam()) {
    EXPECT_EQ((std::vector<size_t>{0, 1, 2}), result.order);
  }
  EXPECT_EQ((uint64_t{count} * 2 + 100) / 3, result.baseProfCount);
}

TEST_P(FunctionOrderTest, AggregatesRepeatedCalls) {
  std::vector<FuncOrder::FunctionProfile> const functions{{100, 7}, {100, 2}};
  auto const result = FuncOrder::compute(
    functions, {{0, 1, 7}, {0, 1, 7}, {0, 1, 7}, {0, 1, 3}}
  );

  EXPECT_EQ(15, result.baseProfCount);
  EXPECT_EQ((std::vector<uint32_t>{0, 1}), result.targetCounts);
  EXPECT_EQ(FuncOrder::compute(functions, {{0, 1, 24}}).order, result.order);
}

TEST_P(FunctionOrderTest, PreservesZeroSampleCallers) {
  std::vector<FuncOrder::FunctionProfile> const functions{
    {100, 0}, {10, 12}, {20, 0}
  };
  auto const result = FuncOrder::compute(functions, {{0, 1, 12}});

  auto sorted = result.order;
  std::sort(sorted.begin(), sorted.end());
  EXPECT_EQ((std::vector<size_t>{0, 1, 2}), sorted);
  ASSERT_EQ(3, result.order.size());
  EXPECT_EQ(2, result.order.back());
  if (!GetParam()) {
    EXPECT_EQ((std::vector<size_t>{1, 0, 2}), result.order);
  }
  EXPECT_EQ(4, result.baseProfCount);
  EXPECT_EQ((std::vector<uint32_t>{0, 1, 0}), result.targetCounts);

  auto const cold = FuncOrder::compute({{1, 0}, {1, 0}}, {});
  EXPECT_EQ((std::vector<size_t>{0, 1}), cold.order);
  EXPECT_EQ(0, cold.baseProfCount);
  EXPECT_EQ((std::vector<uint32_t>{0, 0}), cold.targetCounts);
}

TEST_P(FunctionOrderTest, KeepsNativeCachesUnchanged) {
  auto const cachedOrder = FuncOrder::get();
  auto const cachedCounts = FuncOrder::getTargetCounts();
  std::vector<FuncOrder::FunctionProfile> const functions{{100, 10}, {100, 90}};
  std::vector<FuncOrder::CallEdge> const edges{
    {0, 1, 10}, {1, 0, 90}
  };
  auto const first = FuncOrder::compute(functions, edges);
  auto const repeated = FuncOrder::compute(functions, edges);

  EXPECT_EQ(first.order, repeated.order);
  EXPECT_EQ(90, first.baseProfCount);
  EXPECT_EQ(first.baseProfCount, repeated.baseProfCount);
  EXPECT_EQ((std::vector<uint32_t>{1, 1}), first.targetCounts);
  EXPECT_EQ(first.targetCounts, repeated.targetCounts);

  auto const empty = FuncOrder::compute({}, {});
  EXPECT_TRUE(empty.order.empty());
  EXPECT_EQ(0, empty.baseProfCount);
  EXPECT_TRUE(empty.targetCounts.empty());
  EXPECT_EQ(cachedOrder, FuncOrder::get());
  EXPECT_EQ(cachedCounts, FuncOrder::getTargetCounts());
}

INSTANTIATE_TEST_SUITE_P(
  Algorithms, FunctionOrderTest, testing::Values(false, true)
);


} // namespace
} // namespace HPHP::jit
