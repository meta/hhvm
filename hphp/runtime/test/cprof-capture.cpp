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

#include "hphp/runtime/vm/jit/cprof-capture.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include <folly/ScopeGuard.h>
#include <folly/testing/TestUtil.h>
#include <gtest/gtest.h>

#include "hphp/runtime/base/rds.h"
#include "hphp/runtime/base/runtime-option.h"
#include "hphp/runtime/base/static-string-table.h"
#include "hphp/runtime/base/string-data.h"
#include "hphp/runtime/vm/as.h"
#include "hphp/runtime/vm/class.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/hhbc.h"
#include "hphp/runtime/vm/jit/cprof-checkpoint.h"
#include "hphp/runtime/vm/jit/cprof-controller.h"
#include "hphp/runtime/vm/jit/cprof-reader.h"
#include "hphp/runtime/vm/jit/cprof-target-profile.h"
#include "hphp/runtime/vm/jit/decref-profile.h"
#include "hphp/runtime/vm/jit/func-order.h"
#include "hphp/runtime/vm/jit/prof-data.h"
#include "hphp/runtime/vm/jit/region-selection.h"
#include "hphp/runtime/vm/jit/target-profile-key.h"
#include "hphp/runtime/vm/named-entity.h"
#include "hphp/runtime/vm/preclass.h"
#include "hphp/runtime/vm/unit-emitter.h"
#include "hphp/runtime/vm/unit.h"
#include "hphp/util/assertions.h"
#include "hphp/util/configs/jit.h"
#include "hphp/util/configs/repo.h"
#include "hphp/util/configs/server.h"
#include "hphp/util/service-data.h"
#include "hphp/util/sha1.h"

namespace HPHP::jit::cprof {
namespace {

constexpr auto kUnitPath = "hphp/runtime/test/cont-prof-capture-test.php";

constexpr auto kHhas = R"HHAS(
.function N cont_prof_capture_test_81d926f4(named N $x = DV) {
  .declvars $y $z;
main:
  Null
  PopC
  Null
  RetC None
DV:
  Null
  PopL $x
  Enter main
}

.function N cont_prof_capture_required_test_81d926f4(N $x) {
main:
  Null
  RetC None
}

.function N cont_prof_capture_refresh_test_81d926f4() {
  Null
  RetC None
}

.function N cont_prof_capture_async_test_81d926f4(N $x) isAsync {
  CGetL $x
  Await
  PopC
  Null
  RetC None
}
)HHAS";

struct DestroyTestUnit {
  void operator()(Unit* unit) const {
    if (!unit) return;

    for (auto const func : unit->funcs()) {
      auto const named = func->getNamedFunc();
      if (named->getCachedFunc() == func) {
        named->setCachedFunc(nullptr);
      }
    }
    unit->startDestroy();
  }
};

using TestUnit = std::unique_ptr<Unit, DestroyTestUnit>;

TestUnit makeTestUnit() {
  auto const emitter = assemble_string(
    kHhas,
    kUnitPath,
    SHA1{"2222222222222222222222222222222222222222"},
    nullptr,
    UnitEmitterAttributes::defaults(),
    false
  );
  if (!emitter || emitter->m_fatalUnit) return nullptr;
  return TestUnit{emitter->create().release()};
}

TransID addProfileTranslation(
  ProfData& profData,
  SrcKey start,
  int regionLength,
  int64_t executionCount,
  SBInvOffset spOffset = SBInvOffset{0},
  GuardedLocations preconditions = {},
  RegionDesc::BlockIdSet incoming = {},
  PostConditions postConditions = {}
) {
  auto region = std::make_shared<RegionDesc>();
  auto const block = region->addBlock(start, regionLength, spOffset);
  for (auto const& precondition : preconditions) {
    block->addPreCondition(precondition);
  }

  auto const transId = profData.allocTransID();
  region->incoming(std::move(incoming));
  profData.addTransProfile(transId, region, postConditions, 0);

  always_assert(executionCount >= 0);
  always_assert(executionCount <= profData.counterDefault());
  *profData.transCounterAddr(transId) =
    profData.counterDefault() - executionCount;
  return transId;
}

DecRefProfile makeDecRefProfileValue(
  uint32_t total,
  uint32_t refcounted,
  uint32_t released,
  uint32_t decremented,
  uint32_t arrayOfUncountedReleaseCount,
  DataType datatype
) {
  return {
    total,
    refcounted,
    released,
    decremented,
    arrayOfUncountedReleaseCount,
    datatype,
  };
}

struct ScopedDecRefProfile {
  ScopedDecRefProfile(
    TransID transId,
    Offset bytecodeOffset,
    const StringData* name,
    const DecRefProfile& value
  )
    : m_key{
        static_cast<DecRefProfile*>(nullptr),
        transId,
        bytecodeOffset,
        name,
      }
    , m_handle{
        rds::bind<DecRefProfile, rds::Mode::Local>(
          rds::Symbol{m_key}
        ).handle()
      } {
    set(value);
  }

  ~ScopedDecRefProfile() {
    rds::unbind(rds::Symbol{m_key}, m_handle);
  }

  ScopedDecRefProfile(const ScopedDecRefProfile&) = delete;
  ScopedDecRefProfile& operator=(const ScopedDecRefProfile&) = delete;

  void set(const DecRefProfile& value) {
    rds::handleToRef<DecRefProfile, rds::Mode::Local>(m_handle) = value;
  }

private:
  rds::Profile m_key;
  rds::Handle m_handle;
};

template<class T>
void appendTargetProfilePayload(std::vector<uint8_t>& payload, T value) {
  static_assert(std::is_unsigned_v<T>);

  auto const bytes = reinterpret_cast<const uint8_t*>(&value);
  payload.insert(payload.end(), bytes, bytes + sizeof(value));
}

ContProfTargetProfile makeContProfDecRefTargetProfile(
  Offset bytecodeOffset,
  int32_t profileId,
  const DecRefProfile& value
) {
  std::vector<uint8_t> payload;
  appendTargetProfilePayload(payload, static_cast<uint32_t>(value.total));
  appendTargetProfilePayload(
    payload,
    static_cast<uint32_t>(value.refcounted)
  );
  appendTargetProfilePayload(payload, static_cast<uint32_t>(value.released));
  appendTargetProfilePayload(
    payload,
    static_cast<uint32_t>(value.decremented)
  );
  appendTargetProfilePayload(
    payload,
    static_cast<uint32_t>(value.arrayOfUncountedReleaseCount)
  );
  appendTargetProfilePayload(payload, static_cast<uint8_t>(value.datatype));

  return {
    ContProfTargetProfileKind::DecRef,
    bytecodeOffset,
    decRefProfileKey(profileId)->toCppString(),
    std::move(payload),
  };
}

struct ContProfCaptureTest : testing::Test {
  static void SetUpTestSuite() {
    s_unit = makeTestUnit();
    ASSERT_NE(nullptr, s_unit);
    ASSERT_EQ(4, s_unit->funcs().size());

    s_func = s_unit->funcs()[0];
    s_requiredFunc = s_unit->funcs()[1];
    s_refreshFunc = s_unit->funcs()[2];
    ASSERT_EQ(3, s_func->numLocals());
    ASSERT_EQ(1, s_func->numFuncEntryInputs());
    ASSERT_EQ(1, s_requiredFunc->numRequiredPositionalParams());
    s_midOffset = instrLen(s_func->at(0));
    ASSERT_GT(s_midOffset, 0);
    ASSERT_TRUE(s_func->contains(s_midOffset));
    ASSERT_FALSE(s_func->isEntry(s_midOffset));
    s_emptyMidOffset = s_midOffset + instrLen(s_func->at(s_midOffset));
    ASSERT_TRUE(s_func->contains(s_emptyMidOffset));
    ASSERT_FALSE(s_func->isEntry(s_emptyMidOffset));
    s_unit->merge();
  }

  static void TearDownTestSuite() {
    s_func = nullptr;
    s_requiredFunc = nullptr;
    s_refreshFunc = nullptr;
    s_unit.reset();
  }

  static Func* func() { return s_func; }
  static Func* requiredFunc() { return s_requiredFunc; }
  static Func* refreshFunc() { return s_refreshFunc; }
  static Func* asyncFunc() { return s_unit->funcs()[3]; }

  static SrcKey mid() { return SrcKey{func(), s_midOffset, ResumeMode::None}; }

  static SrcKey emptyMid() {
    return SrcKey{func(), s_emptyMidOffset, ResumeMode::None};
  }

private:
  static inline TestUnit s_unit;
  static inline Func* s_func{nullptr};
  static inline Func* s_requiredFunc{nullptr};
  static inline Func* s_refreshFunc{nullptr};
  static inline Offset s_midOffset{0};
  static inline Offset s_emptyMidOffset{0};
};

void expectEntryOnlyRecord(
  const std::optional<ContProfProfileRecord>& record
) {
  ASSERT_TRUE(record);

  std::vector<ContProfProfileTranslation> const expected{
    {ContProfStartKind::FuncEntry, 0, 2, 7},
  };
  EXPECT_EQ(expected, record->translations);
}

using Rejection = ContProfCaptureRejection;

void expectRejections(
  const ContProfCaptureStats& stats,
  std::initializer_list<std::pair<Rejection, size_t>> counts
) {
  decltype(stats.rejections) expected{};
  for (auto const& [reason, count] : counts) {
    expected[static_cast<size_t>(reason)] = count;
  }
  EXPECT_EQ(expected, stats.rejections);
}

TEST_F(ContProfCaptureTest, ResetsStatsWhenNoProfileTranslations) {
  ProfData profData;
  ContProfCaptureStats stats{};
  stats.translationsExamined = 7;
  stats.translationsEligible = 3;
  stats.translationsRetained = 2;
  stats.translationsAdditionalVariantsRetained = 1;
  stats.translationsNonzeroStack = 1;
  stats.stackPostconditionOmittedSlots = 1;
  stats.translationsWithOmittedStackPostconditions = 1;
  stats.missingRegions = 1;
  stats.multipleBlockRegions = 1;
  stats.mismatchedBlockStarts = 1;
  stats.invalidStackOffsets = 1;
  stats.emptyBlocks = 1;
  stats.prologueCallerSites = 1;
  stats.entryCallerSites = 1;
  stats.duplicateCallerSites = 1;
  stats.unmappedCallers = 1;
  stats.nonProfileCallers = 1;
  stats.invalidCallers = 1;
  stats.zeroCountCallers = 1;
  stats.retainedCallerSites = 1;
  stats.callerEdges = 1;
  stats.stackPostconditionNoCandidates = true;
  stats.stackPostconditionNoContinuations = true;
  stats.stackPostconditionRejections.fill(1);
  stats.rejections.fill(1);
  std::vector<TransID> sourceTransIds{0};

  EXPECT_FALSE(snapshotContProfProfileRecord(
    profData, *func(), &sourceTransIds, &stats
  ));
  EXPECT_TRUE(sourceTransIds.empty());
  EXPECT_EQ(0, stats.translationsExamined);
  EXPECT_EQ(0, stats.translationsEligible);
  EXPECT_EQ(0, stats.translationsRetained);
  EXPECT_EQ(0, stats.translationsAdditionalVariantsRetained);
  EXPECT_EQ(0, stats.translationsNonzeroStack);
  EXPECT_EQ(0, stats.stackPostconditionOmittedSlots);
  EXPECT_EQ(0, stats.translationsWithOmittedStackPostconditions);
  EXPECT_EQ(0, stats.missingRegions);
  EXPECT_EQ(0, stats.multipleBlockRegions);
  EXPECT_EQ(0, stats.mismatchedBlockStarts);
  EXPECT_EQ(0, stats.invalidStackOffsets);
  EXPECT_EQ(0, stats.emptyBlocks);
  EXPECT_EQ(0, stats.prologueCallerSites);
  EXPECT_EQ(0, stats.entryCallerSites);
  EXPECT_EQ(0, stats.duplicateCallerSites);
  EXPECT_EQ(0, stats.unmappedCallers);
  EXPECT_EQ(0, stats.nonProfileCallers);
  EXPECT_EQ(0, stats.invalidCallers);
  EXPECT_EQ(0, stats.zeroCountCallers);
  EXPECT_EQ(0, stats.retainedCallerSites);
  EXPECT_EQ(0, stats.callerEdges);
  EXPECT_FALSE(stats.stackPostconditionNoCandidates);
  EXPECT_FALSE(stats.stackPostconditionNoContinuations);
  EXPECT_EQ((decltype(stats.stackPostconditionRejections){}),
            stats.stackPostconditionRejections);
  expectRejections(stats, {{Rejection::NoProfileTranslations, 1}});
}

TEST(ContProfCapture, BuiltinWithoutProfilesIsNotAnInvalidFunctionKey) {
  auto const builtin = Func::lookup(makeStaticString("strlen"));
  ASSERT_NE(nullptr, builtin);
  ASSERT_TRUE(builtin->isBuiltin());
  ASSERT_TRUE(makeContProfFuncKey(*builtin));
  ProfData profData;
  ContProfCaptureStats stats{};

  EXPECT_FALSE(snapshotContProfProfileRecord(
    profData, *builtin, nullptr, &stats
  ));
  EXPECT_EQ(0, stats.translationsExamined);
  EXPECT_EQ(0, stats.translationsEligible);
  expectRejections(stats, {{Rejection::NoProfileTranslations, 1}});
}

TEST_F(ContProfCaptureTest, PreservesIncomingAcrossProfileRenumbering) {
  ProfData profData;
  profData.resetCounters(100);

  auto const transId = profData.allocTransID();
  auto const laterTransId = profData.allocTransID();
  auto region = std::make_shared<RegionDesc>();
  auto const oldId = region->addBlock(emptyMid(), 1, SBInvOffset{0})->id();
  region->incoming({transId, laterTransId});

  profData.addTransProfile(transId, region, PostConditions{}, 0);

  auto const record = profData.transRec(transId);
  ASSERT_NE(nullptr, record);
  auto const& published = *record->region();
  ASSERT_EQ(1, published.blocks().size());
  EXPECT_EQ(transId, published.entry()->id());
  EXPECT_TRUE(published.hasBlock(transId));
  EXPECT_FALSE(published.hasBlock(oldId));
  EXPECT_FALSE(published.hasBlock(laterTransId));
  RegionDesc::BlockIdSet const expectedIncoming{transId, laterTransId};
  ASSERT_NE(nullptr, published.incoming());
  EXPECT_EQ(expectedIncoming, *published.incoming());
  EXPECT_TRUE(published.preds(transId).empty());
  EXPECT_TRUE(published.succs(transId).empty());
}

TEST_F(ContProfCaptureTest, CapturesNonzeroTranslations) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  auto const named = SrcKey{func(), 0, true, SrcKey::FuncEntryTag{}};

  addProfileTranslation(profData, named, 1, 11);
  auto const mainTransId = addProfileTranslation(profData, main, 2, 7);
  addProfileTranslation(
    profData,
    emptyMid(),
    1,
    13,
    SBInvOffset{0},
    {},
    {mainTransId}
  );
  addProfileTranslation(profData, main, 3, 0);

  ContProfCaptureStats stats{};
  auto const record = snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  );
  ASSERT_TRUE(record);
  EXPECT_EQ(4, stats.translationsExamined);
  EXPECT_EQ(3, stats.translationsEligible);
  expectRejections(stats, {{Rejection::ZeroExecutionCount, 1}});

  auto const expectedKey = makeContProfFuncKey(*func());
  ASSERT_TRUE(expectedKey);

  std::vector<ContProfProfileTranslation> const expected{
    {ContProfStartKind::FuncEntry, 0, 2, 7},
    {ContProfStartKind::NamedParamsFuncEntry, 0, 1, 11},
    {
      ContProfStartKind::Bytecode,
      static_cast<uint32_t>(emptyMid().offset()),
      1,
      13,
      {},
      {0},
    },
  };
  EXPECT_EQ(*expectedKey, record->header.funcKey);
  EXPECT_GT(record->header.capturedAtMs, 0);
  EXPECT_EQ(18, record->functionExecutions());
  EXPECT_EQ(expected, record->translations);
}

TEST_F(ContProfCaptureTest, RetainsEntryVariantsInDeterministicOrder) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  auto const cold = addProfileTranslation(profData, main, 3, 5);
  auto const longer = addProfileTranslation(profData, main, 2, 7);
  auto const shorter = addProfileTranslation(profData, main, 1, 7);
  profData.transRec(cold)->setAsmSize(128);
  profData.transRec(shorter)->setAsmSize(32);

  ContProfCaptureStats stats{};
  std::vector<TransID> sourceTransIds;
  auto const record = snapshotContProfProfileRecord(
    profData, *func(), &sourceTransIds, &stats
  );
  ASSERT_TRUE(record);
  EXPECT_EQ(3, stats.translationsExamined);
  EXPECT_EQ(3, stats.translationsEligible);
  EXPECT_EQ(3, stats.translationsRetained);
  EXPECT_EQ(2, stats.translationsAdditionalVariantsRetained);
  expectRejections(stats, {});

  std::vector<ContProfProfileTranslation> expected{
    {ContProfStartKind::FuncEntry, 0, 1, 7},
    {ContProfStartKind::FuncEntry, 0, 2, 7},
    {ContProfStartKind::FuncEntry, 0, 3, 5},
  };
  expected.front().asmSize = 32;
  expected.back().asmSize = 128;
  EXPECT_EQ(19, record->functionExecutions());
  EXPECT_EQ(expected, record->translations);
  EXPECT_EQ((std::vector<TransID>{shorter, longer, cold}), sourceTransIds);
}

TEST_F(ContProfCaptureTest, CapturesFullFunctionOrderingBeforeFiltering) {
  ProfData profData;
  profData.resetCounters(100);
  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  auto const duplicate = addProfileTranslation(profData, main, 2, 5);
  auto const selected = addProfileTranslation(profData, main, 2, 7);
  auto const rejected = addProfileTranslation(
    profData, main, 2, 11, SBInvOffset{1}
  );
  auto const continuation = addProfileTranslation(profData, emptyMid(), 1, 13);
  profData.transRec(duplicate)->setAsmSize(100);
  profData.transRec(selected)->setAsmSize(20);
  profData.transRec(rejected)->setAsmSize(40);
  profData.transRec(continuation)->setAsmSize(80);
  auto const prologue = profData.allocTransID();
  profData.addTransProfPrologue(
    prologue, SrcKey{func(), 0, SrcKey::PrologueTag{}}, 0, 500
  );
  *profData.transCounterAddr(prologue) = profData.counterDefault() - 95;

  ContProfCaptureStats stats{};
  auto const record = snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  );
  ASSERT_TRUE(record);
  EXPECT_EQ((FuncOrder::FunctionProfile{241, 23}), record->ordering);
  EXPECT_EQ(12, record->functionExecutions());
  ASSERT_EQ(3, record->translations.size());
  EXPECT_EQ(20, record->translations[0].asmSize);
  EXPECT_EQ(100, record->translations[1].asmSize);
  EXPECT_EQ(80, record->translations[2].asmSize);
  EXPECT_EQ(4, stats.translationsExamined);
  EXPECT_EQ(3, stats.translationsEligible);
  EXPECT_EQ(3, stats.translationsRetained);
  EXPECT_EQ(1, stats.translationsAdditionalVariantsRetained);
  expectRejections(stats, {{Rejection::UnexpectedBlock, 1}});
}

TEST_F(ContProfCaptureTest, CapturesObservedProloguesIncludingZeroCount) {
  ProfData profData;
  profData.resetCounters(100);
  auto const function = requiredFunc();
  addProfileTranslation(
    profData, SrcKey{function, 1, false, SrcKey::FuncEntryTag{}}, 1, 7
  );

  auto const excessArgs = function->numNonVariadicParams() + 1;
  std::vector<ContProfProfilePrologue> const prologues{
    {0, 0, 0}, {excessArgs, 9, 48},
  };
  std::vector<TransID> expectedPrologueTransIds;
  for (auto const& prologue : prologues) {
    auto const transId = profData.allocTransID();
    expectedPrologueTransIds.push_back(transId);
    profData.addTransProfPrologue(
      transId,
      SrcKey{function, prologue.numArgs, SrcKey::PrologueTag{}},
      prologue.numArgs,
      prologue.asmSize
    );
    *profData.transCounterAddr(transId) =
      profData.counterDefault() - prologue.executionCount;
  }

  std::vector<TransID> sourceTransIds;
  std::vector<TransID> sourcePrologueTransIds;
  auto const record = snapshotContProfProfileRecord(
    profData, *function, &sourceTransIds, nullptr, &sourcePrologueTransIds
  );
  ASSERT_TRUE(record);
  EXPECT_EQ(prologues, record->prologues);
  EXPECT_EQ(7, record->functionExecutions());
  EXPECT_EQ(record->translations.size(), sourceTransIds.size());
  EXPECT_EQ(expectedPrologueTransIds, sourcePrologueTransIds);
  EXPECT_TRUE(isContProfProfileRecordCompatible(*record, *function));
}

TEST_F(ContProfCaptureTest, AggregatesCallerOccurrencesAcrossPrologues) {
  ProfData profData;
  profData.resetCounters(100);
  addProfileTranslation(
    profData, SrcKey{requiredFunc(), 1, false, SrcKey::FuncEntryTag{}}, 1, 7
  );
  auto const caller = addProfileTranslation(
    profData, SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}}, 1, 5
  );
  auto const secondTranslation = addProfileTranslation(profData, mid(), 1, 2);
  auto const zero = addProfileTranslation(profData, emptyMid(), 1, 0);
  auto const otherCaller = addProfileTranslation(
    profData, SrcKey{refreshFunc(), 0, false, SrcKey::FuncEntryTag{}}, 1, 3
  );
  auto const missingRecord = profData.allocTransID();

  std::array<TransID, 2> prologues;
  for (uint32_t numArgs = 0; numArgs < prologues.size(); ++numArgs) {
    auto const id = profData.allocTransID();
    profData.addTransProfPrologue(
      id, SrcKey{requiredFunc(), numArgs, SrcKey::PrologueTag{}}, numArgs, 32
    );
    prologues[numArgs] = id;
  }
  std::array<uint8_t, 2> callsites{};
  profData.setJmpTransID(&callsites[0], secondTranslation);
  {
    auto const prologue = profData.transRec(prologues[0]);
    auto lock = prologue->lockCallerList();
    for (auto const id : {caller, caller, zero, missingRecord,
                          kInvalidTransID, prologues[1]}) {
      prologue->profCallers().push_back(id);
    }
    prologue->addMainCaller(&callsites[0]);
    prologue->addMainCaller(&callsites[1]);
  }
  {
    auto const prologue = profData.transRec(prologues[1]);
    auto lock = prologue->lockCallerList();
    for (auto const id : {caller, secondTranslation, otherCaller}) {
      prologue->profCallers().push_back(id);
    }
  }

  auto const key = makeContProfFuncKey(*func());
  auto const otherKey = makeContProfFuncKey(*refreshFunc());
  ASSERT_TRUE(key);
  ASSERT_TRUE(otherKey);
  std::vector<ContProfCaller> expected{{*key, 19}, {*otherKey, 3}};
  std::sort(expected.begin(), expected.end(), [](auto const& a, auto const& b) {
    return a.funcKey < b.funcKey;
  });
  ContProfCaptureStats stats;
  auto const record = snapshotContProfProfileRecord(
    profData, *requiredFunc(), nullptr, &stats
  );
  ASSERT_TRUE(record);
  EXPECT_EQ(expected, record->callers);
  EXPECT_EQ(11, stats.prologueCallerSites);
  EXPECT_EQ(0, stats.entryCallerSites);
  EXPECT_EQ(0, stats.duplicateCallerSites);
  EXPECT_EQ(2, stats.unmappedCallers);
  EXPECT_EQ(2, stats.nonProfileCallers);
  EXPECT_EQ(0, stats.invalidCallers);
  EXPECT_EQ(1, stats.zeroCountCallers);
  EXPECT_EQ(6, stats.retainedCallerSites);
  EXPECT_EQ(2, stats.callerEdges);

  *profData.transCounterAddr(caller) = profData.counterDefault() - 99;
  auto const newer = snapshotContProfProfileRecord(profData, *requiredFunc());
  ASSERT_TRUE(newer);
  EXPECT_EQ(expected, record->callers);
  for (auto& value : expected) {
    if (value.funcKey == *key) value.count = 301;
  }
  EXPECT_EQ(expected, newer->callers);
}

TEST_F(ContProfCaptureTest, SaturatesCallerWeights) {
  ProfData profData;
  profData.resetCounters(std::numeric_limits<int64_t>::max());
  addProfileTranslation(
    profData, SrcKey{requiredFunc(), 1, false, SrcKey::FuncEntryTag{}}, 1, 7
  );
  auto const caller = addProfileTranslation(
    profData, SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}}, 1,
    std::numeric_limits<int64_t>::max()
  );
  auto const prologueId = profData.allocTransID();
  profData.addTransProfPrologue(
    prologueId, SrcKey{requiredFunc(), 1, SrcKey::PrologueTag{}}, 1, 32
  );
  {
    auto const prologue = profData.transRec(prologueId);
    auto lock = prologue->lockCallerList();
    for (int i = 0; i < 3; ++i) prologue->profCallers().push_back(caller);
  }
  auto const record = snapshotContProfProfileRecord(profData, *requiredFunc());
  ASSERT_TRUE(record);
  ASSERT_EQ(1, record->callers.size());
  EXPECT_EQ(std::numeric_limits<uint64_t>::max(), record->callers[0].count);
}

TEST_F(ContProfCaptureTest, RetainsBytecodeVariantsInDeterministicOrder) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  addProfileTranslation(profData, main, 2, 7);
  addProfileTranslation(profData, emptyMid(), 3, 5);
  addProfileTranslation(profData, emptyMid(), 2, 7);
  addProfileTranslation(profData, emptyMid(), 1, 7);

  auto const record = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(record);

  std::vector<ContProfProfileTranslation> const expected{
    {ContProfStartKind::FuncEntry, 0, 2, 7},
    {
      ContProfStartKind::Bytecode,
      static_cast<uint32_t>(emptyMid().offset()),
      1,
      7,
    },
    {
      ContProfStartKind::Bytecode,
      static_cast<uint32_t>(emptyMid().offset()),
      2,
      7,
    },
    {
      ContProfStartKind::Bytecode,
      static_cast<uint32_t>(emptyMid().offset()),
      3,
      5,
    },
  };
  EXPECT_EQ(7, record->functionExecutions());
  EXPECT_EQ(expected, record->translations);
}

TEST_F(ContProfCaptureTest, RequiresEntryTranslation) {
  ProfData profData;
  profData.resetCounters(100);

  addProfileTranslation(profData, emptyMid(), 1, 7);

  ContProfCaptureStats stats{};
  EXPECT_FALSE(snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  ));
  EXPECT_EQ(1, stats.translationsExamined);
  EXPECT_EQ(1, stats.translationsEligible);
  EXPECT_EQ(1, stats.translationsRetained);
  EXPECT_EQ(0, stats.translationsAdditionalVariantsRetained);
  expectRejections(stats, {{Rejection::InvalidFinalRecord, 1}});
}

TEST_F(ContProfCaptureTest, PreservesVariantPredecessorsAndSourceIds) {
  ProfData profData;
  profData.resetCounters(100);
  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  auto const coldEntry = addProfileTranslation(profData, main, 2, 5);
  auto const hotEntry = addProfileTranslation(profData, main, 2, 7);
  auto const rejected = addProfileTranslation(
    profData, main, 2, 11, SBInvOffset{1}
  );
  auto const zeroCount = addProfileTranslation(profData, main, 2, 0);
  auto const coldMid = addProfileTranslation(
    profData, mid(), 1, 3, SBInvOffset{1}, {}, {coldEntry, rejected}
  );
  auto const hotMid = addProfileTranslation(
    profData, mid(), 1, 4, SBInvOffset{1}, {},
    {coldEntry, hotEntry, zeroCount}
  );

  ContProfCaptureStats stats{};
  std::vector<TransID> sourceTransIds;
  auto const record = snapshotContProfProfileRecord(
    profData, *func(), &sourceTransIds, &stats
  );
  ASSERT_TRUE(record);
  ASSERT_EQ(4, record->translations.size());
  EXPECT_EQ((std::vector<TransID>{hotEntry, coldEntry, hotMid, coldMid}),
            sourceTransIds);
  // Identical transported guards do not collapse distinct native variants.
  EXPECT_EQ(record->translations[0].localTypeGuards,
            record->translations[1].localTypeGuards);
  EXPECT_EQ(7, record->translations[0].executionCount);
  EXPECT_EQ(5, record->translations[1].executionCount);
  EXPECT_EQ(4, record->translations[2].executionCount);
  EXPECT_EQ(3, record->translations[3].executionCount);
  EXPECT_EQ((std::vector<uint32_t>{0, 1}), record->translations[2].incoming);
  EXPECT_EQ((std::vector<uint32_t>{1}), record->translations[3].incoming);
  EXPECT_TRUE(isContProfProfileRecordCompatible(*record, *func()));
  EXPECT_EQ(6, stats.translationsExamined);
  EXPECT_EQ(4, stats.translationsEligible);
  EXPECT_EQ(4, stats.translationsRetained);
  EXPECT_EQ(2, stats.translationsAdditionalVariantsRetained);
  EXPECT_EQ(2, stats.translationsNonzeroStack);
  expectRejections(stats, {
    {Rejection::UnexpectedBlock, 1}, {Rejection::ZeroExecutionCount, 1}
  });
}

TEST_F(ContProfCaptureTest, CapturesNonzeroStackStateAndIncoming) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  PostConditions entryPosts{};
  entryPosts.refined = {{Location::Stack{SBInvOffset{1}}, TInitNull}};
  auto const entryId = addProfileTranslation(
    profData, main, 2, 7, SBInvOffset{0}, {}, {}, entryPosts
  );
  PostConditions posts{};
  posts.refined = {{Location::Stack{SBInvOffset{1}}, TInt}};
  posts.changed = {{Location::Stack{SBInvOffset{1}}, TCell}};
  auto const midId = addProfileTranslation(
    profData, mid(), 1, 5, SBInvOffset{1},
    {{Location::Stack{SBInvOffset{1}}, Type::cns(int64_t{42}),
      DataTypeSpecific}},
    {entryId}, posts
  );
  addProfileTranslation(profData, mid(), 1, 11, SBInvOffset{-1});

  ContProfCaptureStats stats{};
  std::vector<TransID> ids;
  auto const record = snapshotContProfProfileRecord(
    profData, *func(), &ids, &stats
  );
  ASSERT_TRUE(record);
  ASSERT_EQ(2, record->translations.size());
  EXPECT_EQ((std::vector<TransID>{entryId, midId}), ids);
  EXPECT_EQ((std::vector<ContProfStackPostCondition>{
              {1, false, Type::kInitNull}}),
            record->translations.front().stackPostConditions);
  auto const& translation = record->translations.back();
  EXPECT_EQ(1, translation.initialSpOffset);
  EXPECT_EQ((std::vector<ContProfStackTypeGuard>{{1, Type::kInt}}),
            translation.stackTypeGuards);
  // PopC leaves an empty stack, but its changed slot must still be transported.
  EXPECT_EQ((std::vector<ContProfStackPostCondition>{{1, true, Type::kCell}}),
            translation.stackPostConditions);
  EXPECT_EQ((std::vector<uint32_t>{0}), translation.incoming);
  EXPECT_TRUE(isContProfProfileRecordCompatible(*record, *func()));
  EXPECT_EQ(3, stats.translationsExamined);
  EXPECT_EQ(2, stats.translationsEligible);
  EXPECT_EQ(1, stats.translationsNonzeroStack);
  EXPECT_EQ(1, stats.invalidStackOffsets);
  EXPECT_EQ(0, stats.mismatchedBlockStarts);
  EXPECT_EQ(0, stats.emptyBlocks);
  expectRejections(stats, {{Rejection::UnexpectedBlock, 1}});
}

TEST_F(ContProfCaptureTest, SkipsUnsupportedBytecodeTypeGuards) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  addProfileTranslation(profData, main, 2, 7);
  addProfileTranslation(
    profData,
    emptyMid(),
    1,
    5,
    SBInvOffset{0},
    {{Location::Stack{SBInvOffset{0}}, TObj, DataTypeSpecific}}
  );
  addProfileTranslation(
    profData,
    emptyMid(),
    1,
    11,
    SBInvOffset{0},
    {{Location::MBase{0}, TObj, DataTypeSpecific}}
  );

  ContProfCaptureStats stats{};
  expectEntryOnlyRecord(snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  ));
  expectRejections(stats, {
    {Rejection::InvalidLocalTypeGuards, 1},
    {Rejection::InvalidStackTypeGuards, 1},
  });
}

TEST_F(ContProfCaptureTest, RejectsInvalidStackLocations) {
  ProfData profData;
  profData.resetCounters(100);
  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  addProfileTranslation(profData, main, 2, 7);
  for (auto const index : {-1, 0, 2}) {
    addProfileTranslation(
      profData, mid(), 1, 5, SBInvOffset{1},
      {{Location::Stack{SBInvOffset{index}}, TInt, DataTypeSpecific}}
    );
  }
  for (auto const index : {-1, 0, static_cast<int>(func()->maxStackCells()) + 1}) {
    PostConditions posts{};
    posts.changed = {{Location::Stack{SBInvOffset{index}}, TInt}};
    addProfileTranslation(
      profData, mid(), 1, 5, SBInvOffset{1}, {}, {}, posts
    );
  }
  ContProfCaptureStats stats{};
  expectEntryOnlyRecord(snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  ));
  expectRejections(stats, {
    {Rejection::InvalidStackTypeGuards, 3},
    {Rejection::InvalidStackPostconditions, 3},
  });
  EXPECT_EQ((decltype(stats.stackPostconditionRejections){2, 1, 0, 0}),
            stats.stackPostconditionRejections);
  EXPECT_FALSE(stats.stackPostconditionNoCandidates);
  EXPECT_TRUE(stats.stackPostconditionNoContinuations);
}

TEST_F(ContProfCaptureTest, OmitsOnlyClearedStackSlotsPastFrame) {
  ProfData profData;
  profData.resetCounters(100);
  addProfileTranslation(
    profData, SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}}, 2, 7
  );
  auto const bound = static_cast<int32_t>(func()->maxStackCells());
  ASSERT_GT(bound, 1);
  auto const outside = Location::Stack{SBInvOffset{bound + 1}};
  PostConditions posts{};
  posts.changed = {
    {outside, TCell},
    {Location::Stack{SBInvOffset{1}}, TCell},
    {Location::Stack{SBInvOffset{bound}}, TCell},
  };
  for (auto const count : {5, 0}) {
    addProfileTranslation(
      profData, mid(), 1, count, SBInvOffset{1}, {}, {}, posts
    );
  }
  posts.refined = {{outside, TCell}};
  addProfileTranslation(profData, mid(), 1, 5, SBInvOffset{1}, {}, {}, posts);
  posts.refined.clear();
  posts.changed.push_back({Location::Stack{SBInvOffset{1}}, TBottom});
  addProfileTranslation(profData, mid(), 1, 5, SBInvOffset{1}, {}, {}, posts);
  for (auto const index : {-1, 0}) {
    posts.changed = {{Location::Stack{SBInvOffset{index}}, TCell}};
    addProfileTranslation(profData, mid(), 1, 5, SBInvOffset{1}, {}, {}, posts);
  }

  ContProfCaptureStats stats;
  auto const record = snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  );
  ASSERT_TRUE(record);
  ASSERT_EQ(2, record->translations.size());
  EXPECT_EQ((std::vector<ContProfStackPostCondition>{
              {1, true, Type::kCell},
              {static_cast<uint32_t>(bound), true, Type::kCell}}),
            record->translations.back().stackPostConditions);
  EXPECT_TRUE(isContProfProfileRecordCompatible(*record, *func()));
  EXPECT_EQ(1, stats.stackPostconditionOmittedSlots);
  EXPECT_EQ(1, stats.translationsWithOmittedStackPostconditions);
  EXPECT_FALSE(stats.stackPostconditionNoContinuations);
  EXPECT_EQ((decltype(stats.stackPostconditionRejections){2, 1, 1, 0}),
            stats.stackPostconditionRejections);
  expectRejections(stats, {
    {Rejection::InvalidStackPostconditions, 4},
    {Rejection::ZeroExecutionCount, 1},
  });
}

TEST_F(ContProfCaptureTest, CountsFirstStackPostconditionRejection) {
  ProfData profData;
  profData.resetCounters(100);
  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  addProfileTranslation(profData, main, 2, 7);
  for (auto const type : {TBottom, TStkPtr}) {
    PostConditions posts{};
    posts.refined = {{Location::Stack{SBInvOffset{1}}, type}};
    posts.changed = {{Location::Stack{SBInvOffset{0}}, TBottom}};
    addProfileTranslation(
      profData, mid(), 1, 5, SBInvOffset{1}, {}, {}, posts
    );
  }
  PostConditions posts{};
  posts.changed = {{Location::Stack{SBInvOffset{0}}, TBottom}};
  addProfileTranslation(
    profData, mid(), 1, 5, SBInvOffset{1}, {}, {}, posts
  );

  ContProfCaptureStats stats;
  expectEntryOnlyRecord(snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  ));
  EXPECT_EQ((decltype(stats.stackPostconditionRejections){1, 0, 1, 1}),
            stats.stackPostconditionRejections);
  expectRejections(stats, {{Rejection::InvalidStackPostconditions, 3}});
}

TEST_F(ContProfCaptureTest, CountsStackPostconditionCandidateLoss) {
  struct Case {
    int64_t count;
    bool entry;
    bool alternative;
  };
  for (auto const test : {Case{5, true, false}, Case{0, true, false},
                          Case{5, false, false}, Case{5, true, true}}) {
    SCOPED_TRACE(testing::Message() << test.count << ' ' << test.entry
                                  << ' ' << test.alternative);
    ProfData profData;
    profData.resetCounters(100);
    if (test.entry) {
      addProfileTranslation(
        profData, SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}}, 2, 7
      );
    }
    PostConditions posts{};
    posts.changed = {{Location::Stack{SBInvOffset{1}}, TBottom}};
    addProfileTranslation(
      profData, mid(), 1, test.count, SBInvOffset{1}, {}, {}, posts
    );
    if (test.alternative) {
      addProfileTranslation(profData, mid(), 1, 5, SBInvOffset{1});
    }

    ContProfCaptureStats stats;
    auto const record = snapshotContProfProfileRecord(
      profData, *func(), nullptr, &stats
    );
    EXPECT_EQ(test.entry, record.has_value());
    EXPECT_EQ(!test.entry && !test.alternative,
              stats.stackPostconditionNoCandidates);
    EXPECT_EQ(test.count > 0 && !test.alternative,
              stats.stackPostconditionNoContinuations);
    EXPECT_EQ((decltype(stats.stackPostconditionRejections){0, 0, 1, 0}),
              stats.stackPostconditionRejections);
  }
}

TEST_F(ContProfCaptureTest, ExportsStackPostconditionFailuresWithoutCandidates) {
  auto const counters = [] {
    std::array<int64_t, 4> result;
    auto const names = {"bottom_type", "functions", "no_candidates",
                        "no_continuations"};
    size_t i = 0;
    for (auto const name : names) {
      result[i++] = ServiceData::exportCounterByKey(
        std::string{"jit.cprof.capture.stack_postconditions."} + name
      ).value_or(0);
    }
    return result;
  };
  auto const before = counters();
  ProfData profData;
  profData.resetCounters(100);
  PostConditions posts{};
  posts.changed = {{Location::Stack{SBInvOffset{1}}, TBottom}};
  addProfileTranslation(
    profData, mid(), 1, 5, SBInvOffset{1}, {}, {}, posts
  );
  EXPECT_FALSE(captureContProfProfile(profData, *func()));
  auto expected = before;
  for (auto& count : expected) ++count;
  EXPECT_EQ(expected, counters());
}

TEST_F(ContProfCaptureTest, SkipsInvalidEntryRegion) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  addProfileTranslation(profData, main, 1, 5, SBInvOffset{1});

  ContProfCaptureStats stats{};
  EXPECT_FALSE(snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  ));
  expectRejections(stats, {
    {Rejection::UnexpectedBlock, 1},
    {Rejection::NoEligibleCandidates, 1},
  });
}

TEST_F(ContProfCaptureTest, CountsFirstTranslationRejection) {
  ProfData profData;
  profData.resetCounters(100);
  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  addProfileTranslation(profData, main, 1, 0, SBInvOffset{1});

  ContProfCaptureStats stats{};
  EXPECT_FALSE(snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  ));
  EXPECT_EQ(1, stats.translationsExamined);
  EXPECT_EQ(0, stats.translationsEligible);
  expectRejections(stats, {
    {Rejection::UnexpectedBlock, 1},
    {Rejection::NoEligibleCandidates, 1},
  });
}

TEST_F(ContProfCaptureTest, CountsZeroExecutionCountWithoutCandidates) {
  ProfData profData;
  profData.resetCounters(100);
  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  addProfileTranslation(profData, main, 1, 0);

  ContProfCaptureStats stats{};
  EXPECT_FALSE(snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  ));
  expectRejections(stats, {
    {Rejection::ZeroExecutionCount, 1},
    {Rejection::NoEligibleCandidates, 1},
  });
}

TEST_F(ContProfCaptureTest, CountsUnexpectedMultiblockRegion) {
  ProfData profData;
  profData.resetCounters(100);
  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  auto const transId = addProfileTranslation(profData, main, 1, 7);
  // addTransProfile requires one block; alter it afterwards to exercise the
  // defensive rejection of an unexpected region shape.
  profData.transRec(transId)->region()->addBlock(emptyMid(), 1, SBInvOffset{0});

  ContProfCaptureStats stats{};
  EXPECT_FALSE(snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  ));
  EXPECT_EQ(1, stats.multipleBlockRegions);
  EXPECT_EQ(0, stats.missingRegions);
  expectRejections(stats, {
    {Rejection::UnexpectedRegion, 1},
    {Rejection::NoEligibleCandidates, 1},
  });
}

TEST_F(ContProfCaptureTest, CapturesAsyncResumeProfilesSeparately) {
  auto const f = asyncFunc();
  ASSERT_TRUE(f->isAsyncFunction());
  auto offset = instrLen(f->at(0));
  ASSERT_EQ(Op::Await, peek_op(f->at(offset)));
  offset += instrLen(f->at(offset));
  ASSERT_EQ(Op::PopC, peek_op(f->at(offset)));

  ProfData profData;
  profData.resetCounters(2'000'000);
  auto const entry = addProfileTranslation(
    profData, SrcKey{f, 1, false, SrcKey::FuncEntryTag{}}, 3, 500
  );
  auto const resumed = addProfileTranslation(
    profData, SrcKey{f, offset, ResumeMode::Async}, 1, 1'000'000,
    SBInvOffset{1}, {{Location::Stack{SBInvOffset{1}}, TStr, DataTypeSpecific}}
  );
  auto const eager = addProfileTranslation(
    profData, SrcKey{f, offset, ResumeMode::None}, 1, 23, SBInvOffset{1},
    {{Location::Stack{SBInvOffset{1}}, TInt, DataTypeSpecific}}, {entry}
  );
  auto const variant = addProfileTranslation(
    profData, SrcKey{f, offset, ResumeMode::Async}, 1, 17, SBInvOffset{1},
    {{Location::Stack{SBInvOffset{1}}, TInt, DataTypeSpecific}}
  );
  auto const value = makeDecRefProfileValue(100, 90, 60, 30, 0, KindOfString);
  ScopedDecRefProfile target{resumed, offset, decRefProfileKey(-1), value};

  ContProfCaptureStats stats;
  std::vector<TransID> ids;
  auto const record = snapshotContProfProfileRecord(profData, *f, &ids, &stats);
  ASSERT_TRUE(record);
  EXPECT_TRUE(isContProfProfileRecordCompatible(*record, *f));
  EXPECT_EQ((std::vector<TransID>{entry, eager, resumed, variant}), ids);
  EXPECT_EQ(500, record->functionExecutions());
  EXPECT_EQ(4, stats.translationsRetained);
  EXPECT_EQ(1, stats.translationsAdditionalVariantsRetained);
  EXPECT_FALSE(stats.stackPostconditionNoContinuations);
  expectRejections(stats, {});
  ASSERT_EQ(4, record->translations.size());
  EXPECT_EQ(ContProfStartKind::Bytecode, record->translations[1].startKind);
  auto const& saved = record->translations[2];
  EXPECT_EQ(ContProfStartKind::AsyncBytecode, saved.startKind);
  EXPECT_EQ(offset, saved.offset());
  EXPECT_EQ(1, saved.initialSpOffset);
  EXPECT_EQ(1'000'000, saved.executionCount);
  EXPECT_EQ((std::vector<ContProfStackTypeGuard>{{1, Type::kStr}}),
            saved.stackTypeGuards);
  ASSERT_TRUE(captureContProfProfile(profData, *f));
  auto const records = snapshotContProfProfileRecords();
  auto const stored = std::find_if(records.begin(), records.end(),
    [&](auto const& r) { return r.header.funcKey == record->header.funcKey; }
  );
  ASSERT_NE(records.end(), stored);
  ASSERT_EQ(4, stored->translations.size());
  EXPECT_EQ((std::vector<ContProfTargetProfile>{
    makeContProfDecRefTargetProfile(offset, -1, value)
  }), stored->translations[2].targetProfiles);
  EXPECT_TRUE(stored->translations[1].targetProfiles.empty());
  EXPECT_TRUE(stored->translations[3].targetProfiles.empty());
}

TEST_F(ContProfCaptureTest, CountsUnsupportedResumesAndInvalidBytecodeStarts) {
  ProfData profData;
  profData.resetCounters(100);
  addProfileTranslation(
    profData, SrcKey{func(), emptyMid().offset(), ResumeMode::Async}, 1, 7
  );
  addProfileTranslation(profData, SrcKey{func(), 0, ResumeMode::None}, 1, 7);

  ContProfCaptureStats stats{};
  EXPECT_FALSE(snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  ));
  EXPECT_EQ(2, stats.translationsExamined);
  EXPECT_EQ(0, stats.translationsEligible);
  expectRejections(stats, {
    {Rejection::PrologueOrResumedTranslation, 1},
    {Rejection::InvalidEntry, 1},
    {Rejection::NoEligibleCandidates, 1},
  });
}

TEST_F(ContProfCaptureTest, SkipsUnusableTranslations) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  addProfileTranslation(profData, main, 1, 5, SBInvOffset{1});
  addProfileTranslation(profData, main, 2, 9);

  auto const record = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(record);

  std::vector<ContProfProfileTranslation> const expected{
    {ContProfStartKind::FuncEntry, 0, 2, 9},
  };
  EXPECT_EQ(9, record->functionExecutions());
  EXPECT_EQ(expected, record->translations);
}

TEST_F(ContProfCaptureTest, CapturesCanonicalLocalTypeGuards) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  GuardedLocations const preconditions{
    {Location::Local{1}, TStaticStr, DataTypeSpecific},
    {
      Location::Local{0},
      Type::cns(int64_t{42}),
      DataTypeSpecific,
    },
    {Location::Local{0}, TInt, DataTypeSpecific},
    {Location::Local{1}, TCell, DataTypeGeneric},
  };

  addProfileTranslation(profData, main, 2, 7);
  addProfileTranslation(
    profData,
    emptyMid(),
    1,
    11,
    SBInvOffset{0},
    preconditions
  );

  auto const record = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(record);

  std::vector<ContProfProfileTranslation> const expected{
    {ContProfStartKind::FuncEntry, 0, 2, 7},
    {
      ContProfStartKind::Bytecode,
      static_cast<uint32_t>(emptyMid().offset()),
      1,
      11,
      {
        {0, Type::kInt},
        {1, Type::kStaticStr},
      },
    },
  };
  EXPECT_EQ(expected, record->translations);
}

TEST_F(ContProfCaptureTest, CapturesObjectClassGuards) {
  auto const oldRepo = std::exchange(Cfg::Repo::Authoritative, true);
  SCOPE_EXIT { Cfg::Repo::Authoritative = oldRepo; };
  auto const cls = Class::lookup(makeStaticString("Exception"));
  ASSERT_NE(nullptr, cls);
  ASSERT_TRUE(classHasPersistentRDS(cls));
  auto const path = contProfUnitPath(*cls->preClass()->unit());
  ASSERT_TRUE(path);
  auto const exact = Type::ExactObj(cls);
  auto const sub = Type::SubObj(cls);
  ProfData profData;
  profData.resetCounters(100);
  auto const entry = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  addProfileTranslation(profData, entry, 2, 7);
  PostConditions posts;
  posts.refined = {
    {Location::Local{0}, exact},
    {Location::Stack{SBInvOffset{1}}, sub},
  };
  addProfileTranslation(
    profData, mid(), 1, 11, SBInvOffset{1},
    {
      {Location::Local{0}, exact, DataTypeSpecialized},
      {Location::Stack{SBInvOffset{1}}, sub, DataTypeSpecialized},
    },
    {}, posts
  );
  auto const record = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(record);
  ASSERT_EQ(2, record->translations.size());
  auto const& translation = record->translations.back();
  ASSERT_EQ(1, translation.localTypeGuards.size());
  ASSERT_EQ(1, translation.stackTypeGuards.size());
  EXPECT_EQ((ContProfLocalTypeGuard{
    0, Type::kObj, DataTypeSpecific,
    std::make_shared<const ContProfClassGuard>(ContProfClassGuard{
      *path, "Exception", ContProfClassGuard::Kind::Exact
    }),
  }), translation.localTypeGuards.front());
  EXPECT_EQ((ContProfStackTypeGuard{
    1, Type::kObj, DataTypeSpecific,
    std::make_shared<const ContProfClassGuard>(ContProfClassGuard{
      *path, "Exception", ContProfClassGuard::Kind::Sub
    }),
  }), translation.stackTypeGuards.front());
  EXPECT_EQ((std::vector<ContProfLocalPostCondition>{{0, false, Type::kObj}}),
            translation.localPostConditions);
  EXPECT_EQ((std::vector<ContProfStackPostCondition>{{1, false, Type::kObj}}),
            translation.stackPostConditions);

  Cfg::Repo::Authoritative = false;
  auto const nonRepo = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(nonRepo);
  EXPECT_FALSE(nonRepo->translations.back().localTypeGuards.front().classGuard);
  EXPECT_FALSE(nonRepo->translations.back().stackTypeGuards.front().classGuard);
}

TEST_F(ContProfCaptureTest, DropsConflictingClassGuards) {
  auto const oldRepo = std::exchange(Cfg::Repo::Authoritative, true);
  SCOPE_EXIT { Cfg::Repo::Authoritative = oldRepo; };
  auto const cls = Class::lookup(makeStaticString("Exception"));
  ASSERT_NE(nullptr, cls);
  auto const exact = Type::ExactObj(cls);
  auto const sub = Type::SubObj(cls);
  ProfData profData;
  profData.resetCounters(100);
  addProfileTranslation(
    profData, SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}}, 2, 7
  );
  addProfileTranslation(
    profData, emptyMid(), 1, 11, SBInvOffset{0},
    {
      {Location::Local{0}, exact, DataTypeSpecialized},
      {Location::Local{0}, sub, DataTypeSpecialized},
      {Location::Local{1}, exact, DataTypeSpecialized},
      {Location::Local{1}, exact, DataTypeSpecialized},
      {Location::Local{2}, exact, DataTypeSpecific},
    }
  );
  auto const record = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(record);
  ASSERT_EQ(2, record->translations.size());
  auto const& guards = record->translations.back().localTypeGuards;
  ASSERT_EQ(3, guards.size());
  EXPECT_FALSE(guards[0].classGuard);
  ASSERT_TRUE(guards[1].classGuard);
  EXPECT_EQ(ContProfClassGuard::Kind::Exact, guards[1].classGuard->kind);
  EXPECT_FALSE(guards[2].classGuard);
}

TEST_F(ContProfCaptureTest, CapturesUnionLocalTypeGuard) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  GuardedLocations const preconditions{
    {Location::Local{0}, TInt | TBool, DataTypeCountnessInit},
  };

  addProfileTranslation(profData, main, 2, 7);
  addProfileTranslation(
    profData,
    emptyMid(),
    1,
    11,
    SBInvOffset{0},
    preconditions
  );

  auto const record = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(record);
  ASSERT_EQ(2, record->translations.size());
  std::vector<ContProfLocalTypeGuard> const expected{
    {0, Type::kUncountedInit, DataTypeCountnessInit},
  };
  EXPECT_EQ(expected, record->translations.back().localTypeGuards);
}

TEST_F(ContProfCaptureTest, CapturesEntryUnionLocalTypeGuard) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  GuardedLocations const preconditions{
    {Location::Local{0}, TVec | TDict, DataTypeGeneric},
  };

  addProfileTranslation(
    profData,
    main,
    2,
    7,
    SBInvOffset{0},
    preconditions
  );

  auto const record = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(record);
  ASSERT_EQ(1, record->translations.size());
  std::vector<ContProfLocalTypeGuard> const expected{
    {0, Type::kArrLike, DataTypeGeneric},
  };
  EXPECT_EQ(expected, record->translations.front().localTypeGuards);
}

TEST_F(ContProfCaptureTest, KeepsCountnessAndDropsSpecializedGuardCategories) {
  ProfData profData;
  profData.resetCounters(100);
  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  addProfileTranslation(profData, main, 2, 7);
  addProfileTranslation(
    profData, emptyMid(), 1, 11, SBInvOffset{0},
    {
      {Location::Local{0}, TInt | TBool, DataTypeCountnessInit},
      {Location::Local{1}, TVec.narrowToVanilla(), DataTypeSpecialized},
      {Location::Local{2}, TStaticStr, DataTypeCountnessInit},
      {Location::Local{2}, TStaticStr, DataTypeSpecific},
    }
  );

  auto const record = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(record);
  ASSERT_EQ(2, record->translations.size());
  std::vector<ContProfLocalTypeGuard> const expected{
    {0, Type::kUncountedInit, DataTypeCountnessInit},
    {1, Type::kVec, DataTypeSpecific},
    {2, Type::kStaticStr, DataTypeSpecific},
  };
  EXPECT_EQ(expected, record->translations.back().localTypeGuards);
}

TEST_F(ContProfCaptureTest, CapturesEntryLocalTypeGuard) {
  ProfData profData;
  profData.resetCounters(100);

  auto const entry = SrcKey{
    func(),
    func()->numPositionalParams(),
    false,
    SrcKey::FuncEntryTag{},
  };
  GuardedLocations const preconditions{
    {Location::Local{0}, TInt, DataTypeSpecific},
  };

  addProfileTranslation(
    profData,
    entry,
    2,
    7,
    SBInvOffset{0},
    preconditions
  );

  auto const record = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(record);

  std::vector<ContProfProfileTranslation> const expected{
    {
      ContProfStartKind::FuncEntry,
      func()->numPositionalParams(),
      2,
      7,
      {{0, Type::kInt}},
    },
  };
  EXPECT_EQ(expected, record->translations);
}

TEST_F(ContProfCaptureTest, SkipsEntryGuardOutsideEntryInputs) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  GuardedLocations const preconditions{
    {Location::Local{func()->numFuncEntryInputs()}, TInt, DataTypeSpecific},
  };

  addProfileTranslation(
    profData,
    main,
    2,
    7,
    SBInvOffset{0},
    preconditions
  );

  EXPECT_FALSE(snapshotContProfProfileRecord(profData, *func()));
}

TEST_F(ContProfCaptureTest, CapturesGuardedRequiredArgumentEntry) {
  ProfData profData;
  profData.resetCounters(100);

  auto const entry = SrcKey{requiredFunc(), 1, false, SrcKey::FuncEntryTag{}};
  GuardedLocations const preconditions{
    {Location::Local{0}, TInt, DataTypeSpecific},
  };

  addProfileTranslation(
    profData,
    entry,
    1,
    7,
    SBInvOffset{0},
    preconditions
  );

  ContProfCaptureStats stats{};
  auto const record = snapshotContProfProfileRecord(
    profData, *requiredFunc(), nullptr, &stats
  );
  ASSERT_TRUE(record);
  expectRejections(stats, {});

  std::vector<ContProfProfileTranslation> const expected{
    {ContProfStartKind::FuncEntry, 1, 1, 7, {{0, Type::kInt}}},
  };
  EXPECT_EQ(expected, record->translations);
}

TEST_F(ContProfCaptureTest, SkipsConflictingLocalTypeGuards) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  GuardedLocations const preconditions{
    {Location::Local{0}, TInt, DataTypeSpecific},
    {Location::Local{0}, TStr, DataTypeSpecific},
  };

  addProfileTranslation(profData, main, 2, 7);
  addProfileTranslation(
    profData,
    emptyMid(),
    1,
    11,
    SBInvOffset{0},
    preconditions
  );

  expectEntryOnlyRecord(snapshotContProfProfileRecord(profData, *func()));
}

TEST_F(ContProfCaptureTest, SkipsOutOfRangeLocalTypeGuard) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  GuardedLocations const preconditions{
    {
      Location::Local{
        static_cast<uint32_t>(func()->numLocals())
      },
      TInt,
      DataTypeSpecific,
    },
  };

  addProfileTranslation(profData, main, 2, 7);
  addProfileTranslation(
    profData,
    emptyMid(),
    1,
    11,
    SBInvOffset{0},
    preconditions
  );

  expectEntryOnlyRecord(snapshotContProfProfileRecord(profData, *func()));
}

TEST_F(ContProfCaptureTest, CapturesLocalPostConditions) {
  ProfData profData;
  profData.resetCounters(100);

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  PostConditions postConditions{};
  postConditions.changed = {
    {Location::Local{0}, Type::cns(int64_t{42})},
    {Location::Local{1}, TInt | TStr},
  };
  postConditions.refined = {
    {Location::Local{2}, TStaticStr | TInt},
  };

  addProfileTranslation(profData, main, 2, 7);
  addProfileTranslation(
    profData,
    emptyMid(),
    1,
    11,
    SBInvOffset{0},
    {},
    {},
    postConditions
  );

  auto const record = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(record);

  std::vector<ContProfLocalPostCondition> const expected{
    {0, true, Type::kInt},
    {1, true, Type::kInt | Type::kStr},
    {2, false, Type::kStaticStr | Type::kInt},
  };
  ASSERT_EQ(2, record->translations.size());
  EXPECT_EQ(expected, record->translations.back().localPostConditions);
}

TEST_F(ContProfCaptureTest, CountsInvalidLocalPostconditions) {
  ProfData profData;
  profData.resetCounters(100);
  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  addProfileTranslation(profData, main, 2, 7);
  for (auto const type : {TBottom, TStkPtr}) {
    PostConditions posts{};
    posts.changed = {{Location::Local{0}, type}};
    addProfileTranslation(
      profData, emptyMid(), 1, 11, SBInvOffset{0}, {}, {}, posts
    );
  }
  PostConditions posts{};
  posts.refined = {
    {Location::Local{static_cast<uint32_t>(func()->numLocals())}, TInt},
  };
  addProfileTranslation(
    profData, emptyMid(), 1, 11, SBInvOffset{0}, {}, {}, posts
  );

  ContProfCaptureStats stats{};
  expectEntryOnlyRecord(snapshotContProfProfileRecord(
    profData, *func(), nullptr, &stats
  ));
  EXPECT_EQ(4, stats.translationsExamined);
  EXPECT_EQ(1, stats.translationsEligible);
  expectRejections(stats, {{Rejection::InvalidLocalPostconditions, 3}});
}

TEST_F(ContProfCaptureTest, CountsOnlyEnabledCaptureOpportunities) {
  auto const enabled = std::exchange(Cfg::Jit::ContProfCaptureEnabled, false);
  SCOPE_EXIT { Cfg::Jit::ContProfCaptureEnabled = enabled; };
  ProfData profData;
  auto const opportunities = ServiceData::exportCounterByKey(
    "jit.cprof.capture.opportunities"
  );
  auto const asyncOpportunities = ServiceData::exportCounterByKey(
    "jit.cprof.capture.async_opportunities"
  );
  auto const inactive = ServiceData::exportCounterByKey(
    "jit.cprof.capture.skipped_inactive"
  );
  auto const attempts = ServiceData::exportCounterByKey(
    "jit.cprof.capture.attempts"
  );
  auto const opportunitiesBefore = opportunities.value_or(0);
  auto const asyncOpportunitiesBefore = asyncOpportunities.value_or(0);
  auto const inactiveBefore = inactive.value_or(0);

  maybeCaptureContProfProfile(profData, *func(), 0, true /* async */);
  EXPECT_EQ(opportunities, ServiceData::exportCounterByKey(
    "jit.cprof.capture.opportunities"
  ));
  EXPECT_EQ(inactive, ServiceData::exportCounterByKey(
    "jit.cprof.capture.skipped_inactive"
  ));
  EXPECT_EQ(asyncOpportunities, ServiceData::exportCounterByKey(
    "jit.cprof.capture.async_opportunities"
  ));

  Cfg::Jit::ContProfCaptureEnabled = true;
  ASSERT_FALSE(contProfActive());
  maybeCaptureContProfProfile(profData, *func(), 0, false /* async */);
  EXPECT_EQ(opportunitiesBefore + 1, ServiceData::exportCounterByKey(
    "jit.cprof.capture.opportunities"
  ).value_or(0));
  EXPECT_EQ(inactiveBefore + 1, ServiceData::exportCounterByKey(
    "jit.cprof.capture.skipped_inactive"
  ).value_or(0));
  EXPECT_EQ(asyncOpportunities, ServiceData::exportCounterByKey(
    "jit.cprof.capture.async_opportunities"
  ));
  maybeCaptureContProfProfile(profData, *func(), 0, true /* async */);
  EXPECT_EQ(opportunitiesBefore + 2, ServiceData::exportCounterByKey(
    "jit.cprof.capture.opportunities"
  ).value_or(0));
  EXPECT_EQ(asyncOpportunitiesBefore + 1, ServiceData::exportCounterByKey(
    "jit.cprof.capture.async_opportunities"
  ).value_or(0));
  EXPECT_EQ(inactiveBefore + 2, ServiceData::exportCounterByKey(
    "jit.cprof.capture.skipped_inactive"
  ).value_or(0));
  EXPECT_EQ(attempts, ServiceData::exportCounterByKey(
    "jit.cprof.capture.attempts"
  ));
}

TEST_F(ContProfCaptureTest, StoresFirstRecordAndFinalizesTargetProfilesOnce) {
  auto const before = snapshotContProfProfileRecords();
  auto const counters = [] {
    return std::array{
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.attempts").value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.snapshot_successes").value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.snapshot_failures").value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.stored_records").value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.duplicates").value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.translations_examined").value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.translations_eligible").value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.translations_retained").value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.translations_additional_variants_retained"
      ).value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.rejected.invalid_stack_offset").value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.records").value_or(0),
    };
  };
  auto const countersBefore = counters();
  for (auto const count : countersBefore) ASSERT_GE(count, 0);
  EXPECT_EQ(before.size(), countersBefore.back());
  auto const missingProfiles = ServiceData::exportCounterByKey(
    "jit.cprof.capture.rejected.no_profile_translations"
  ).value_or(0);
  auto const unexpectedBlocks = ServiceData::exportCounterByKey(
    "jit.cprof.capture.rejected.unexpected_block"
  ).value_or(0);

  ProfData profData;
  profData.resetCounters(100);
  EXPECT_FALSE(captureContProfProfile(profData, *func()));

  auto const main = SrcKey{func(), 0, false, SrcKey::FuncEntryTag{}};
  auto const additionalMainTransId = addProfileTranslation(profData, main, 3, 5);
  auto const selectedMainTransId = addProfileTranslation(profData, main, 2, 7);
  addProfileTranslation(profData, main, 1, 5, SBInvOffset{1});
  addProfileTranslation(profData, main, 1, 5, SBInvOffset{-1});
  auto const midTransId = addProfileTranslation(
    profData,
    emptyMid(),
    1,
    13,
    SBInvOffset{0}
  );
  auto const prologueTransId = profData.allocTransID();
  profData.addTransProfPrologue(
    prologueTransId, SrcKey{func(), 0, SrcKey::PrologueTag{}}, 0, 32
  );
  *profData.transCounterAddr(prologueTransId) = profData.counterDefault() - 7;

  auto const selectedDefaultValue =
    makeDecRefProfileValue(9, 6, 2, 3, 1, KindOfString);
  ScopedDecRefProfile selectedDefault{
    selectedMainTransId,
    kTargetProfileFuncEntryOffset,
    decRefProfileKey(-1),
    selectedDefaultValue,
  };

  auto const direct = snapshotContProfProfileRecord(profData, *func());
  ASSERT_TRUE(direct);
  ASSERT_EQ(3, direct->translations.size());
  for (auto const& translation : direct->translations) {
    EXPECT_TRUE(translation.targetProfiles.empty());
  }

  EXPECT_TRUE(captureContProfProfile(profData, *func()));

  auto const laterMainTransId = addProfileTranslation(profData, main, 1, 11);
  EXPECT_FALSE(captureContProfProfile(profData, *func()));

  auto const selectedNamedValue =
    makeDecRefProfileValue(17, 12, 3, 5, 1, KindOfObject);
  ScopedDecRefProfile const selectedNamed{
    selectedMainTransId,
    0,
    decRefProfileKey(2'000'000),
    selectedNamedValue,
  };
  ScopedDecRefProfile selectedPrologue{
    prologueTransId, kTargetProfilePrologueOffset, decRefProfileKey(-1),
    selectedNamedValue,
  };
  ScopedDecRefProfile const wrongPrologueSite{
    prologueTransId, 0, decRefProfileKey(-1), selectedNamedValue,
  };
  auto const selectedMidValue =
    makeDecRefProfileValue(11, 8, 2, 4, 0, kInvalidDataType);
  ScopedDecRefProfile const selectedMid{
    midTransId,
    emptyMid().offset(),
    decRefProfileKey(2'000'001),
    selectedMidValue,
  };
  auto const additionalValue =
    makeDecRefProfileValue(23, 15, 4, 7, 1, KindOfVec);
  ScopedDecRefProfile const additional{
    additionalMainTransId,
    0,
    decRefProfileKey(2'000'002),
    additionalValue,
  };
  ScopedDecRefProfile const later{
    laterMainTransId,
    0,
    decRefProfileKey(2'000'003),
    makeDecRefProfileValue(29, 19, 5, 8, 2, KindOfDict),
  };
  ScopedDecRefProfile const negativeOffset{
    selectedMainTransId,
    Offset{-1},
    decRefProfileKey(2'000'011),
    makeDecRefProfileValue(7, 4, 1, 2, 0, KindOfString),
  };
  ScopedDecRefProfile const outsideFunction{
    selectedMainTransId,
    func()->bclen(),
    decRefProfileKey(2'000'012),
    makeDecRefProfileValue(7, 4, 1, 2, 0, KindOfString),
  };
  ScopedDecRefProfile const zero{
    selectedMainTransId,
    0,
    decRefProfileKey(2'000'014),
    makeDecRefProfileValue(0, 0, 0, 0, 0, kExtraInvalidDataType),
  };

  auto const requiredTransId = addProfileTranslation(
    profData,
    SrcKey{requiredFunc(), 1, false, SrcKey::FuncEntryTag{}},
    2,
    5
  );
  EXPECT_TRUE(captureContProfProfile(profData, *requiredFunc()));

  auto const records = snapshotContProfProfileRecords();
  ASSERT_EQ(before.size() + 2, records.size());

  auto const expectedKey = makeContProfFuncKey(*func());
  ASSERT_TRUE(expectedKey);

  auto const stored = std::find_if(
    records.begin(),
    records.end(),
    [&](auto const& record) {
      return record.header.funcKey == *expectedKey;
    }
  );
  ASSERT_NE(records.end(), stored);

  EXPECT_EQ(12, stored->functionExecutions());
  ASSERT_EQ(3, stored->translations.size());
  ASSERT_EQ(1, stored->prologues.size());
  ASSERT_EQ(1, stored->prologues[0].targetProfiles.size());
  EXPECT_EQ(
    makeContProfDecRefTargetProfile(
      kTargetProfilePrologueOffset, -1, selectedNamedValue
    ),
    stored->prologues[0].targetProfiles[0]
  );

  auto const& entry = stored->translations[0];
  EXPECT_EQ(ContProfStartKind::FuncEntry, entry.startKind);
  EXPECT_EQ(2, entry.regionLength);
  EXPECT_EQ(7, entry.executionCount);
  ASSERT_EQ(2, entry.targetProfiles.size());
  EXPECT_EQ(
    makeContProfDecRefTargetProfile(
      kTargetProfileFuncEntryOffset, -1, selectedDefaultValue
    ),
    entry.targetProfiles[0]
  );
  EXPECT_EQ(
    makeContProfDecRefTargetProfile(0, 2'000'000, selectedNamedValue),
    entry.targetProfiles[1]
  );

  auto const& additionalEntry = stored->translations[1];
  EXPECT_EQ(ContProfStartKind::FuncEntry, additionalEntry.startKind);
  EXPECT_EQ(3, additionalEntry.regionLength);
  EXPECT_EQ(5, additionalEntry.executionCount);
  ASSERT_EQ(1, additionalEntry.targetProfiles.size());
  EXPECT_EQ(
    makeContProfDecRefTargetProfile(0, 2'000'002, additionalValue),
    additionalEntry.targetProfiles[0]
  );

  auto const& bytecode = stored->translations[2];
  ASSERT_EQ(ContProfStartKind::Bytecode, bytecode.startKind);
  EXPECT_EQ(emptyMid().offset(), bytecode.offset());
  EXPECT_EQ(13, bytecode.executionCount);
  ASSERT_EQ(1, bytecode.targetProfiles.size());
  EXPECT_EQ(
    makeContProfDecRefTargetProfile(
      emptyMid().offset(),
      2'000'001,
      selectedMidValue
    ),
    bytecode.targetProfiles[0]
  );

  selectedDefault.set(
    makeDecRefProfileValue(31, 21, 6, 9, 2, KindOfVec)
  );
  selectedPrologue.set(
    makeDecRefProfileValue(37, 23, 8, 9, 2, KindOfVec)
  );

  auto const requiredKey = makeContProfFuncKey(*requiredFunc());
  ASSERT_TRUE(requiredKey);
  auto const required = std::find_if(
    records.begin(),
    records.end(),
    [&](auto const& record) {
      return record.header.funcKey == *requiredKey;
    }
  );
  ASSERT_NE(records.end(), required);
  ASSERT_EQ(1, required->translations.size());
  EXPECT_TRUE(required->translations[0].targetProfiles.empty());

  // Even a sweep with no target profiles finalizes the record.
  ScopedDecRefProfile const afterFinalization{
    requiredTransId,
    0,
    decRefProfileKey(-1),
    selectedDefaultValue,
  };
  EXPECT_EQ(records, snapshotContProfProfileRecords());

  // The direct snapshot above is not a capture attempt. The controller saw
  // one failure, two new records, and one valid duplicate snapshot.
  auto const countersAfter = counters();
  std::array<int64_t, 11> const deltas{4, 3, 1, 2, 1, 12, 8, 8, 3, 4, 2};
  for (size_t i = 0; i < deltas.size(); ++i) {
    EXPECT_EQ(countersBefore[i] + deltas[i], countersAfter[i]);
  }
  EXPECT_EQ(records.size(), countersAfter.back());
  EXPECT_EQ(missingProfiles + 1, ServiceData::exportCounterByKey(
    "jit.cprof.capture.rejected.no_profile_translations"
  ).value_or(0));
  EXPECT_EQ(unexpectedBlocks + 4, ServiceData::exportCounterByKey(
    "jit.cprof.capture.rejected.unexpected_block"
  ).value_or(0));
}

TEST_F(ContProfCaptureTest, ReplacesRetainedRecordAndRewritesCheckpoint) {
  auto const counters = [] {
    return std::array{
      ServiceData::exportCounterByKey(
        "jit.cprof.startup.retained_records").value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.replaced_records").value_or(0),
      ServiceData::exportCounterByKey(
        "jit.cprof.capture.stored_records").value_or(0),
    };
  };
  auto expectedCounters = counters();
  for (auto const count : expectedCounters) ASSERT_GE(count, 0);
  auto const before = snapshotContProfProfileRecords();
  auto const key = makeContProfFuncKey(*refreshFunc());
  ASSERT_TRUE(key);
  ContProfProfileRecord original;
  original.header = {*key, 1, 111};
  original.translations = {{ContProfStartKind::FuncEntry, 0, 2, 41}};
  original.translations.front().targetProfiles = {
    makeContProfDecRefTargetProfile(
      0, -1, makeDecRefProfileValue(9, 6, 2, 3, 1, KindOfString)
    ),
  };
  ASSERT_TRUE(retainContProfProfileRecord(original));
  ++expectedCounters[0];
  EXPECT_EQ(expectedCounters, counters());
  EXPECT_EQ(before.size() + 1, numContProfProfileRecords());

  auto duplicate = original;
  duplicate.header.capturedAtMs = 2;
  duplicate.translations.front().executionCount = 99;
  EXPECT_FALSE(retainContProfProfileRecord(duplicate));
  ProfData profData;
  profData.resetCounters(100);
  EXPECT_FALSE(captureContProfProfile(profData, *refreshFunc()));
  EXPECT_EQ(expectedCounters, counters());

  auto const retained = snapshotContProfProfileRecords();
  auto const stored = std::find_if(
    retained.begin(), retained.end(),
    [&](auto const& record) { return record.header.funcKey == *key; }
  );
  ASSERT_NE(retained.end(), stored);
  // Retention is already finalized: no live RDS is needed to preserve it.
  EXPECT_EQ(original, *stored);
  EXPECT_EQ(retained, snapshotContProfProfileRecords());

  folly::test::TemporaryDirectory directory{"cont-prof-refresh"};
  auto const untouched = {"cont-prof-1-1.cprof", "jit.prof", "jit.cprof.tmp"};
  for (auto const name : untouched) {
    ASSERT_TRUE(writeContProfCheckpointFile(
      (directory.path() / name).native(), {original}
    ));
  }
  auto const server = std::exchange(Cfg::Server::Mode, true);
  auto const enabled = std::exchange(Cfg::Jit::ContProfCaptureEnabled, true);
  auto const interval = std::exchange(
    Cfg::Jit::ContProfCheckpointIntervalSeconds, uint32_t{1}
  );
  auto const path = std::exchange(
    Cfg::Jit::ContProfCheckpointDirectory, directory.path().native()
  );
  SCOPE_EXIT {
    stopContProfCheckpointWriter();
    Cfg::Server::Mode = server;
    Cfg::Jit::ContProfCaptureEnabled = enabled;
    Cfg::Jit::ContProfCheckpointIntervalSeconds = interval;
    Cfg::Jit::ContProfCheckpointDirectory = path;
  };
  auto const writes = [] {
    return ServiceData::exportCounterByKey(
      "jit.cprof.checkpoint.write_successes"
    ).value_or(0);
  };
  auto const writesBefore = writes();
  ASSERT_GE(writesBefore, 0);
  startContProfCheckpointWriter();
  ASSERT_TRUE(contProfActive());
  auto const deadline = std::chrono::steady_clock::now() +
    std::chrono::seconds{30};
  std::mutex mutex;
  std::condition_variable condition;
  std::unique_lock lock{mutex};
  // Two scheduled writes must succeed without changing the stored records.
  while (writes() < writesBefore + 2 &&
         std::chrono::steady_clock::now() < deadline) {
    condition.wait_for(lock, std::chrono::milliseconds{20});
  }
  ASSERT_GE(writes(), writesBefore + 2);
  auto const first = readContProfCheckpointDirectory(directory.path().native());
  ASSERT_TRUE(first);
  EXPECT_EQ(1, first->filesRead);
  EXPECT_EQ(retained, first->records);
  auto const checkpoint = (directory.path() / "jit.cprof").native();
  ASSERT_TRUE(readContProfCheckpointFile(checkpoint));

  auto const transId = addProfileTranslation(
    profData, SrcKey{refreshFunc(), 0, false, SrcKey::FuncEntryTag{}}, 3, 7
  );
  maybeCaptureContProfProfile(profData, *refreshFunc(), 42, true /* async */);
  ++expectedCounters[1];
  EXPECT_EQ(expectedCounters, counters());
  EXPECT_EQ(before.size() + 1, numContProfProfileRecords());
  auto const fresh = snapshotContProfProfileRecords();
  auto const replacement = std::find_if(
    fresh.begin(), fresh.end(),
    [&](auto const& record) { return record.header.funcKey == *key; }
  );
  ASSERT_NE(fresh.end(), replacement);
  EXPECT_EQ(42, replacement->header.requestsBeforeOptimize);
  EXPECT_GT(replacement->header.capturedAtMs, original.header.capturedAtMs);
  std::vector<ContProfProfileTranslation> const expected{
    {ContProfStartKind::FuncEntry, 0, 3, 7},
  };
  EXPECT_EQ(expected, replacement->translations);
  EXPECT_EQ(7, replacement->functionExecutions());

  *profData.transCounterAddr(transId) = profData.counterDefault() - 99;
  EXPECT_FALSE(captureContProfProfile(profData, *refreshFunc()));
  EXPECT_FALSE(retainContProfProfileRecord(original));
  EXPECT_EQ(expectedCounters, counters());
  EXPECT_EQ(fresh, snapshotContProfProfileRecords());

  // The final flush includes the replacement despite unchanged cardinality.
  auto const writesBeforeStop = writes();
  stopContProfCheckpointWriter();
  auto const last = readContProfCheckpointDirectory(directory.path().native());
  ASSERT_TRUE(last);
  EXPECT_EQ(fresh, last->records);
  EXPECT_GT(writes(), writesBeforeStop);

  startContProfCheckpointWriter();
  ASSERT_TRUE(contProfActive());
  stopContProfCheckpointWriter();
  auto const restarted =
    readContProfCheckpointDirectory(directory.path().native());
  ASSERT_TRUE(restarted);
  EXPECT_EQ(1, restarted->filesRead);
  EXPECT_EQ(fresh, restarted->records);
  ASSERT_TRUE(readContProfCheckpointFile(checkpoint));
  for (auto const name : untouched) {
    auto const unchanged = readContProfCheckpointFile(
      (directory.path() / name).native()
    );
    ASSERT_TRUE(unchanged);
    EXPECT_EQ(std::vector<ContProfProfileRecord>{original}, unchanged->records);
  }
}

}
}
