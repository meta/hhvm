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

#include <cstdint>
#include <limits>
#include <memory>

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

} // namespace
} // namespace HPHP::jit
