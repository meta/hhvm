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

#include "hphp/runtime/vm/jit/cprof-consume.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <folly/ScopeGuard.h>
#include <folly/testing/TestUtil.h>
#include <gtest/gtest.h>

#include "hphp/runtime/base/array-data.h"
#include "hphp/runtime/base/autoload-handler.h"
#include "hphp/runtime/base/execution-context.h"
#include "hphp/runtime/base/program-functions.h"
#include "hphp/runtime/base/rds.h"
#include "hphp/runtime/base/request-info.h"
#include "hphp/runtime/base/runtime-option.h"
#include "hphp/runtime/base/static-string-table.h"
#include "hphp/runtime/base/unit-cache.h"
#include "hphp/runtime/ext/extension.h"
#include "hphp/runtime/ext/extension-registry.h"
#include "hphp/runtime/vm/as.h"
#include "hphp/runtime/vm/class.h"
#include "hphp/runtime/vm/constant.h"
#include "hphp/runtime/vm/func-emitter.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/hhbc.h"
#include "hphp/runtime/vm/jit/call-target-profile.h"
#include "hphp/runtime/vm/jit/code-cache.h"
#include "hphp/runtime/vm/jit/cprof-capture.h"
#include "hphp/runtime/vm/jit/cprof-checkpoint.h"
#include "hphp/runtime/vm/jit/cprof-controller.h"
#include "hphp/runtime/vm/jit/cprof-key.h"
#include "hphp/runtime/vm/jit/cprof-reader.h"
#include "hphp/runtime/vm/jit/cprof-record.h"
#include "hphp/runtime/vm/jit/cprof-serde.h"
#include "hphp/runtime/vm/jit/cprof-target-profile.h"
#include "hphp/runtime/vm/jit/decref-profile.h"
#include "hphp/runtime/vm/jit/func-order.h"
#include "hphp/runtime/vm/jit/inlining-decider.h"
#include "hphp/runtime/vm/jit/ir-unit.h"
#include "hphp/runtime/vm/jit/irgen-state.h"
#include "hphp/runtime/vm/jit/mcgen-translate.h"
#include "hphp/runtime/vm/jit/mcgen.h"
#include "hphp/runtime/vm/jit/meth-profile.h"
#include "hphp/runtime/vm/jit/prof-data-target-profile.h"
#include "hphp/runtime/vm/jit/prof-data.h"
#include "hphp/runtime/vm/jit/region-selection.h"
#include "hphp/runtime/vm/jit/target-profile-key.h"
#include "hphp/runtime/vm/jit/target-profile.h"
#include "hphp/runtime/vm/jit/tc-internal.h"
#include "hphp/runtime/vm/jit/tc.h"
#include "hphp/runtime/vm/jit/trans-db.h"
#include "hphp/runtime/vm/named-entity.h"
#include "hphp/runtime/vm/preclass.h"
#include "hphp/runtime/vm/repo-autoload-map-builder.h"
#include "hphp/runtime/vm/repo-file.h"
#include "hphp/runtime/vm/repo-global-data.h"
#include "hphp/runtime/vm/unit-emitter.h"
#include "hphp/runtime/vm/unit.h"
#include "hphp/util/blob-encoder.h"
#include "hphp/util/configs/eval.h"
#include "hphp/util/configs/hhir.h"
#include "hphp/util/configs/jit.h"
#include "hphp/util/configs/repo.h"
#include "hphp/util/configs/server.h"
#include "hphp/util/service-data.h"
#include "hphp/util/sha1.h"

namespace HPHP::jit::cprof {
namespace {

constexpr auto kUnitPath = "hphp/runtime/test/cont-prof-consume-test.php";
constexpr auto kHhas = R"HHAS(
.function N cont_prof_consume_alpha_52d9c47b(N $x) {
  .declvars $local;
  Null
  PopC
  Null
  RetC None
}
.function N cont_prof_consume_beta_52d9c47b() {
  Null
  RetC None
}
.function N cont_prof_consume_async_52d9c47b(N $x) isAsync {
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
    auto const preclasses = unit->preclasses();
    for (size_t i = preclasses.size(); i > 0; --i) {
      auto const& preclass = preclasses[i - 1];
      auto const named = preclass->namedType();
      auto const cls = named->getCachedClass();
      if (cls && cls->preClass() == preclass.get()) {
        named->setCachedClass(nullptr);
        cls->destroy();
      }
    }
    unit->startDestroy();
  }
};

std::unique_ptr<Unit, DestroyTestUnit> makeCalleeUnit() {
  constexpr auto hhas = R"HHAS(
.function N cont_prof_consume_callee_c2a07e49() {
  Null
  RetC None
}
.class ContProfConsumeMethBase_c2a07e49 {
  .method [public] N f() {
    Null
    RetC None
  }
}
.class ContProfConsumeMethChild_c2a07e49 extends ContProfConsumeMethBase_c2a07e49 {
  .method [public] N f() {
    Int 1
    RetC None
  }
}
)HHAS";
  auto const emitter = assemble_string(
    hhas,
    "hphp/runtime/test/cont-prof-consume-callee.php",
    SHA1{"6666666666666666666666666666666666666666"},
    nullptr,
    RepoOptions::defaults().packageInfo(),
    UnitEmitterAttributes::defaults(),
    false
  );
  if (!emitter || emitter->m_fatalUnit) return nullptr;
  return std::unique_ptr<Unit, DestroyTestUnit>{emitter->create().release()};
}

template<class T>
std::optional<ContProfTargetProfile> snapshotTestTargetProfile(
  const T& value,
  const StringData* name,
  Offset bytecodeOffset = 0
) {
  auto const key = rds::Profile{
    static_cast<T*>(nullptr), TransID{2'700'000}, bytecodeOffset, name
  };
  auto const handle = rds::bind<T, rds::Mode::Local>(rds::Symbol{key}).handle();
  SCOPE_EXIT { rds::unbind(rds::Symbol{key}, handle); };
  new (&rds::handleToRef<T, rds::Mode::Local>(handle)) T(value);
  return snapshotContProfTargetProfile(key, handle, sizeof(T));
}

struct ContProfConsumeTest : testing::Test {
  void SetUp() override {
    auto const path = std::string{kUnitPath} + "." +
      testing::UnitTest::GetInstance()->current_test_info()->name();
    auto const emitter = assemble_string(
      kHhas,
      path.c_str(),
      SHA1{"3333333333333333333333333333333333333333"},
      nullptr,
      RepoOptions::defaults().packageInfo(),
      UnitEmitterAttributes::defaults(),
      false
    );
    ASSERT_NE(nullptr, emitter);
    ASSERT_FALSE(emitter->m_fatalUnit);
    m_unit.reset(emitter->create().release());
    ASSERT_NE(nullptr, m_unit);
    ASSERT_EQ(3, m_unit->funcs().size());
    m_unit->merge();

    m_alphaFunc = m_unit->funcs()[0];
    m_betaFunc = m_unit->funcs()[1];
    auto const alphaKey = makeContProfFuncKey(*m_alphaFunc);
    auto const betaKey = makeContProfFuncKey(*m_betaFunc);
    ASSERT_TRUE(alphaKey);
    ASSERT_TRUE(betaKey);
    m_alpha.header = {*alphaKey, 1};
    m_alpha.translations = {{ContProfStartKind::FuncEntry, 1, 2, 7}};
    m_alpha.ordering.samples = 7;
    m_beta.header = {*betaKey, 1};
    m_beta.translations = {{ContProfStartKind::FuncEntry, 0, 2, 13}};
    m_beta.ordering.samples = 13;
    m_units.emplace(alphaKey->resolutionUnitPath, m_unit.get());
    m_units.emplace(betaKey->resolutionUnitPath, m_unit.get());
  }

  void checkReuse(double probability, bool captureEnabled);

  std::unique_ptr<Unit, DestroyTestUnit> m_unit;
  Func* m_alphaFunc{nullptr};
  Func* m_betaFunc{nullptr};
  ContProfProfileRecord m_alpha;
  ContProfProfileRecord m_beta;
  std::map<std::string, Unit*> m_units;
};

TEST_F(ContProfConsumeTest, RestoresObjectClassGuards) {
  auto const oldRepo = std::exchange(Cfg::Repo::Authoritative, true);
  SCOPE_EXIT { Cfg::Repo::Authoritative = oldRepo; };
  auto const cls = Class::lookup(makeStaticString("Exception"));
  ASSERT_NE(nullptr, cls);
  ASSERT_TRUE(classHasPersistentRDS(cls));
  auto const path = contProfUnitPath(*cls->preClass()->unit());
  ASSERT_TRUE(path);
  m_units.emplace(*path, cls->preClass()->unit());
  m_alpha.translations.front().localTypeGuards = {{
    0, Type::kObj, DataTypeSpecific,
    std::make_shared<const ContProfClassGuard>(ContProfClassGuard{
      *path, "Exception", ContProfClassGuard::Kind::Exact
    }),
  }};
  ContProfProfileTranslation mid{
    ContProfStartKind::Bytecode,
    static_cast<uint32_t>(instrLen(m_alphaFunc->at(0))), 1, 11,
  };
  mid.initialSpOffset = 1;
  mid.stackTypeGuards = {{
    1, Type::kObj, DataTypeSpecific,
    std::make_shared<const ContProfClassGuard>(ContProfClassGuard{
      *path, "Exception", ContProfClassGuard::Kind::Sub
    }),
  }};
  m_alpha.translations.push_back(mid);
  auto const prepared = prepareContProfStartupCandidates({m_alpha}, m_units, 1);
  ASSERT_EQ(1, prepared.candidates.size());
  auto const& translations = prepared.candidates.front().translations;
  ASSERT_EQ(2, translations.size());
  auto const& local = translations[0].region->blocks().front()->typePreConditions();
  auto const& stack = translations[1].region->blocks().front()->typePreConditions();
  ASSERT_EQ(1, local.size());
  ASSERT_EQ(1, stack.size());
  EXPECT_EQ(Type::ExactObj(cls), local.front().type);
  EXPECT_EQ(Type::SubObj(cls), stack.front().type);
  EXPECT_EQ(DataTypeSpecialized, local.front().category);
  EXPECT_EQ(DataTypeSpecialized, stack.front().category);
  EXPECT_EQ(Location{Location::Local{0}}, local.front().location);
  EXPECT_EQ(Location{Location::Stack{SBInvOffset{1}}}, stack.front().location);
}

TEST_F(ContProfConsumeTest, KeepsGenericGuardsWhenClassIsUnavailable) {
  auto const oldRepo = std::exchange(Cfg::Repo::Authoritative, true);
  SCOPE_EXIT { Cfg::Repo::Authoritative = oldRepo; };
  auto const cls = Class::lookup(makeStaticString("Exception"));
  ASSERT_NE(nullptr, cls);
  auto const path = contProfUnitPath(*cls->preClass()->unit());
  ASSERT_TRUE(path);
  auto const current = ContProfClassGuard{
    *path, "Exception", ContProfClassGuard::Kind::Exact,
  };
  m_alpha.translations.front().localTypeGuards = {{
    0, Type::kObj, DataTypeSpecific,
    std::make_shared<const ContProfClassGuard>(current),
  }};
  auto const checkFallback = [&] {
    auto const prepared = prepareContProfStartupCandidates({m_alpha}, m_units, 1);
    ASSERT_EQ(1, prepared.candidates.size());
    auto const& region = prepared.candidates.front().translations.front().region;
    auto const& guards = region->blocks().front()->typePreConditions();
    ASSERT_EQ(1, guards.size());
    EXPECT_EQ(TObj, guards.front().type);
    EXPECT_EQ(DataTypeSpecific, guards.front().category);
  };
  checkFallback(); // The defining unit is not among the loaded dependencies.
  m_units[*path] = m_unit.get();
  checkFallback(); // A class with the right name must belong to the saved unit.
  m_units[*path] = cls->preClass()->unit();
  auto missing = current;
  missing.className = "MissingContProfGuardClass_9e1ac4";
  m_alpha.translations.front().localTypeGuards.front().classGuard =
    std::make_shared<const ContProfClassGuard>(missing);
  checkFallback();
  // Lookup is case-insensitive, but saved class names are canonical.
  missing.className = "exception";
  m_alpha.translations.front().localTypeGuards.front().classGuard =
    std::make_shared<const ContProfClassGuard>(missing);
  checkFallback();
  m_alpha.translations.front().localTypeGuards.front().classGuard =
    std::make_shared<const ContProfClassGuard>(current);
  Cfg::Repo::Authoritative = false;
  checkFallback();

  auto callee = makeCalleeUnit();
  ASSERT_NE(nullptr, callee);
  callee->merge();
  auto const transient = Class::lookup(
    makeStaticString("ContProfConsumeMethChild_c2a07e49")
  );
  ASSERT_NE(nullptr, transient);
  ASSERT_FALSE(classHasPersistentRDS(transient));
  auto const transientPath = contProfUnitPath(*callee);
  ASSERT_TRUE(transientPath);
  m_units[*transientPath] = callee.get();
  m_alpha.translations.front().localTypeGuards.front().classGuard =
    std::make_shared<const ContProfClassGuard>(ContProfClassGuard{
      *transientPath, transient->name()->toCppString(), current.kind,
    });
  Cfg::Repo::Authoritative = true;
  checkFallback();
  Cfg::Repo::Authoritative = false;
}

TEST_F(ContProfConsumeTest, ReportsPreparedProfileAgeInSeconds) {
  auto const age = ServiceData::createTimeSeries(
    "jit.cprof.startup.prepared_age_seconds",
    {ServiceData::StatsType::AVG}, {std::chrono::seconds{0}}
  );
  auto const beforeSum = age->getSum();
  auto const beforeCount = age->getCounter(ServiceData::StatsType::COUNT, 0);
  ASSERT_TRUE(beforeCount);
  auto const nowMs = [] {
    return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()
      ).count()
    );
  };
  auto const startMs = nowMs();
  m_alpha.header.capturedAtMs = startMs - 120'000;
  m_beta.header.capturedAtMs = startMs - 60'000;
  auto const both = prepareContProfStartupCandidates({m_alpha, m_beta}, m_units, 2);
  ASSERT_EQ(2, both.candidates.size());

  // Count beta again, excluding a hotter stale record and a record left
  // unexamined by the preparation cap.
  auto stale = m_alpha;
  stale.header.funcKey.bytecodeUnitHash = SHA1{uint64_t{2}};
  stale.translations.front().executionCount = 100;
  stale.ordering.samples = 100;
  auto const prepared = prepareContProfStartupCandidates(
    {stale, m_alpha, m_beta}, m_units, 1
  );
  ASSERT_EQ(1, prepared.candidates.size());
  EXPECT_EQ(m_betaFunc, prepared.candidates.front().func);

  // A future timestamp contributes zero age without unsigned underflow.
  m_beta.header.capturedAtMs = std::numeric_limits<uint64_t>::max();
  ASSERT_EQ(1, prepareContProfStartupCandidates({m_beta}, m_units, 1)
                 .candidates.size());
  auto const elapsedSeconds = (nowMs() - startMs) / 1000;
  auto const afterCount = age->getCounter(ServiceData::StatsType::COUNT, 0);
  ASSERT_TRUE(afterCount);
  EXPECT_EQ(4, *afterCount - *beforeCount);
  EXPECT_GE(age->getSum() - beforeSum, 240);
  EXPECT_LE(age->getSum() - beforeSum, 240 + 3 * elapsedSeconds);
  auto const mean = ServiceData::exportCounterByKey(
    "jit.cprof.startup.prepared_age_seconds.avg"
  );
  ASSERT_TRUE(mean);
  EXPECT_EQ(age->getSum() / *afterCount, *mean);
}

TransID addFunctionOrderProfile(ProfData& pd, const Func* func,
                               int64_t count, uint32_t asmSize) {
  auto region = std::make_shared<RegionDesc>();
  region->addBlock(
    SrcKey{func, func->numNonVariadicParams(), false, SrcKey::FuncEntryTag{}},
    1, SBInvOffset{0}
  );
  auto const id = pd.allocTransID();
  pd.addTransProfile(id, region, {}, asmSize);
  *pd.transCounterAddr(id) = pd.counterDefault() - count;
  pd.setProfiling(func);
  return id;
}

TEST_F(ContProfConsumeTest, PreservesNativeFunctionOrderInputs) {
  ProfData pd;
  pd.resetCounters(100);
  auto const alpha = addFunctionOrderProfile(pd, m_alphaFunc, 5, 99);
  addFunctionOrderProfile(pd, m_alphaFunc, 7, 199);
  auto const beta = addFunctionOrderProfile(pd, m_betaFunc, 20, 9);
  auto const addCallers = [&](const Func* callee,
                              const std::vector<TransID>& callers) {
    auto const nargs = callee->numNonVariadicParams();
    auto const id = pd.allocTransID();
    pd.addTransProfPrologue(
      id, SrcKey{callee, nargs, SrcKey::PrologueTag{}}, nargs, 700
    );
    *pd.transCounterAddr(id) = pd.counterDefault() - 95;
    auto const record = pd.transRec(id);
    auto lock = record->lockCallerList();
    for (auto const caller : callers) record->profCallers().push_back(caller);
  };
  addCallers(m_alphaFunc, {beta});
  addCallers(m_betaFunc, {alpha, alpha});

  auto const savedAlpha = snapshotContProfProfileRecord(pd, *m_alphaFunc);
  auto const savedBeta = snapshotContProfProfileRecord(pd, *m_betaFunc);
  ASSERT_TRUE(savedAlpha);
  ASSERT_TRUE(savedBeta);
  EXPECT_EQ((FuncOrder::FunctionProfile{299, 12}), savedAlpha->ordering);
  EXPECT_EQ((FuncOrder::FunctionProfile{10, 20}), savedBeta->ordering);
  EXPECT_EQ(12, savedAlpha->functionExecutions());

  auto const prepared = prepareContProfStartupCandidates(
    {*savedAlpha, *savedBeta}, m_units, 2
  );
  ASSERT_EQ(2, prepared.candidates.size());
  auto const& first = prepared.candidates[0];
  auto const& second = prepared.candidates[1];
  ASSERT_EQ(m_betaFunc, first.func);
  ASSERT_EQ(m_alphaFunc, second.func);
  EXPECT_EQ(savedBeta->ordering, first.ordering);
  EXPECT_EQ(savedAlpha->ordering, second.ordering);
  ASSERT_EQ(1, first.callers.size());
  ASSERT_EQ(1, second.callers.size());
  EXPECT_EQ(savedAlpha->header.funcKey, first.callers[0].funcKey);
  EXPECT_EQ(savedBeta->header.funcKey, second.callers[0].funcKey);

  std::vector<FuncOrder::FunctionProfile> const native{
    FuncOrder::profileFunction(pd, m_betaFunc),
    FuncOrder::profileFunction(pd, m_alphaFunc)
  };
  std::vector<FuncOrder::FunctionProfile> const imported{
    first.ordering, second.ordering
  };
  std::vector<FuncOrder::CallEdge> const nativeEdges{{0, 1, 20}, {1, 0, 10}};
  std::vector<FuncOrder::CallEdge> const importedEdges{
    {0, 1, second.callers[0].count}, {1, 0, first.callers[0].count}
  };
  EXPECT_EQ(native, imported);
  auto const oldHFSortPlus = Cfg::Jit::PGOHFSortPlus;
  SCOPE_EXIT { Cfg::Jit::PGOHFSortPlus = oldHFSortPlus; };
  for (auto const plus : {false, true}) {
    SCOPED_TRACE(plus);
    Cfg::Jit::PGOHFSortPlus = plus;
    auto const expected = FuncOrder::compute(native, nativeEdges);
    auto const result = FuncOrder::compute(imported, importedEdges);
    EXPECT_EQ(expected.order, result.order);
    EXPECT_EQ(20, result.baseProfCount);
    EXPECT_EQ(expected.baseProfCount, result.baseProfCount);
    EXPECT_EQ((std::vector<uint32_t>{1, 1}), result.targetCounts);
    EXPECT_EQ(expected.targetCounts, result.targetCounts);
  }
}

TEST_F(ContProfConsumeTest, StaleHotterRecordDoesNotConsumeSlot) {
  auto stale = m_alpha;
  stale.header.funcKey.bytecodeUnitHash = SHA1{uint64_t{2}};
  stale.translations.front().executionCount = 100;
  stale.ordering.samples = 100;

  auto const prepared = prepareContProfStartupCandidates(
    {stale, m_alpha}, m_units, 1
  );

  ASSERT_EQ(1, prepared.candidates.size());
  auto const& candidate = prepared.candidates.front();
  EXPECT_EQ(m_alphaFunc, candidate.func);
  ASSERT_EQ(1, candidate.translations.size());
  EXPECT_EQ(7, candidate.translations.front().executionCount);
}

TEST_F(ContProfConsumeTest, InstallsVariantsWithStackStateAndIncoming) {
  auto const midOffset = instrLen(m_alphaFunc->at(0));
  auto const midStart = SrcKey{m_alphaFunc, midOffset, ResumeMode::None};
  // The synthetic entry and Null leave one input for the PopC continuation.
  m_alpha.translations.front().regionLength = 2;
  m_alpha.translations.front().localTypeGuards = {
    {0, Type::kUncountedInit, DataTypeCountnessInit},
  };
  m_alpha.translations.front().localPostConditions = {
    {0, true, Type::kInt | Type::kInitNull},
    {1, false, Type::kStr | Type::kInt},
  };
  m_alpha.translations.front().stackPostConditions = {
    {1, false, Type::kInitNull},
  };
  m_alpha.translations.push_back({
    ContProfStartKind::Bytecode,
    static_cast<uint32_t>(midOffset),
    1,
    11,
    {{1, Type::kArrLike, DataTypeGeneric}},
    {0},
    {{0, true, Type::kCell}},
  });
  auto& saved = m_alpha.translations.back();
  saved.initialSpOffset = 1;
  saved.stackTypeGuards = {{1, Type::kInitNull}};
  saved.stackPostConditions = {{1, true, Type::kCell}};

  DecRefProfile const firstValue{7, 5, 2, 3, 0, KindOfString};
  DecRefProfile const secondValue{5, 3, 1, 2, 0, KindOfDict};
  auto const name = decRefProfileKey(0);
  auto const firstTarget = snapshotTestTargetProfile(
    firstValue, name, kTargetProfileFuncEntryOffset
  );
  auto const secondTarget = snapshotTestTargetProfile(
    secondValue, name, kTargetProfileFuncEntryOffset
  );
  ASSERT_TRUE(firstTarget);
  ASSERT_TRUE(secondTarget);
  m_alpha.translations.front().targetProfiles = {*firstTarget};
  auto otherEntry = m_alpha.translations.front();
  otherEntry.executionCount = 5;
  otherEntry.localTypeGuards = {{0, Type::kStr}};
  otherEntry.localPostConditions[0] = {0, false, Type::kStr};
  otherEntry.targetProfiles = {*secondTarget};
  auto otherBytecode = saved;
  otherBytecode.executionCount = 3;
  otherBytecode.localTypeGuards = {{0, Type::kStr}};
  otherBytecode.incoming = {1};
  m_alpha.translations.insert(m_alpha.translations.begin() + 1, otherEntry);
  m_alpha.translations.push_back(otherBytecode);

  auto const prepared = prepareContProfStartupCandidates(
    {m_alpha}, m_units, 1
  );

  ASSERT_EQ(1, prepared.candidates.size());
  auto const& candidate = prepared.candidates.front();
  EXPECT_EQ(m_alphaFunc, candidate.func);
  ASSERT_EQ(4, candidate.translations.size());

  auto const& entry = candidate.translations[0];
  EXPECT_TRUE(entry.start.funcEntry());
  EXPECT_EQ(7, entry.executionCount);
  ASSERT_NE(nullptr, entry.region);
  ASSERT_EQ(1, entry.region->blocks().size());
  GuardedLocations const expectedEntryGuards{
    {Location::Local{0}, TUncountedInit, DataTypeCountnessInit},
  };
  EXPECT_EQ(expectedEntryGuards, entry.region->entry()->typePreConditions());
  EXPECT_TRUE(entry.incoming.empty());
  TypedLocations const expectedChanged{
    {Location::Local{0}, TInt | TInitNull},
  };
  TypedLocations const expectedRefined{
    {Location::Local{1}, TStr | TInt},
    {Location::Stack{SBInvOffset{1}}, TInitNull},
  };
  EXPECT_EQ(expectedChanged, entry.postConditions.changed);
  EXPECT_EQ(expectedRefined, entry.postConditions.refined);

  auto const& translation = candidate.translations[2];
  EXPECT_EQ(midStart, translation.start);
  EXPECT_FALSE(translation.start.anyFuncEntry());
  EXPECT_EQ(11, translation.executionCount);
  ASSERT_NE(nullptr, translation.region);
  ASSERT_EQ(1, translation.region->blocks().size());
  EXPECT_EQ(midStart, translation.region->start());
  auto const block = translation.region->entry();
  EXPECT_EQ(1, block->length());
  EXPECT_EQ(SBInvOffset{1}, block->initialSpOffset());
  GuardedLocations const expectedBytecodeGuards{
    {Location::Local{1}, TArrLike, DataTypeGeneric},
    {Location::Stack{SBInvOffset{1}}, TInitNull, DataTypeSpecific},
  };
  EXPECT_EQ(expectedBytecodeGuards, block->typePreConditions());
  std::vector<uint32_t> const expectedIncoming{0};
  EXPECT_EQ(expectedIncoming, translation.incoming);
  TypedLocations const expectedUnknownChanged{
    {Location::Local{0}, TCell},
    {Location::Stack{SBInvOffset{1}}, TCell},
  };
  EXPECT_EQ(expectedUnknownChanged, translation.postConditions.changed);
  EXPECT_TRUE(translation.postConditions.refined.empty());

  auto const previousProfData = jit::profData();
  auto const createdProfData = globalProfData() == nullptr;
  if (createdProfData) {
    auto const oldPGO = std::exchange(Cfg::Jit::PGO, true);
    SCOPE_EXIT { Cfg::Jit::PGO = oldPGO; };
    processInitProfData();
  }
  SCOPE_EXIT {
    if (createdProfData) discardProfData();
    *rl_profData = previousProfData;
  };
  requestInitProfData();
  auto const profData = jit::profData();
  ASSERT_NE(nullptr, profData);
  auto const hadTargetProfiles = profData->targetProfile() != nullptr;
  SCOPE_EXIT {
    profData->cleanupFunc(m_alphaFunc, {}, {});
    if (!hadTargetProfiles) profData->setTargetProfile(nullptr);
  };
  auto const installed = installContProfStartupCandidates(
    *profData, prepared.candidates
  );
  ASSERT_EQ(1, installed.size());
  auto const ids = profData->funcProfTransIDs(m_alphaFunc);
  ASSERT_EQ(4, ids.size());
  EXPECT_NE(ids[0], ids[1]);
  EXPECT_NE(ids[2], ids[3]);
  std::vector<int64_t> counts;
  for (auto const id : ids) counts.push_back(profData->transCounter(id));
  EXPECT_EQ((std::vector<int64_t>{7, 5, 11, 3}), counts);
  auto const imported = profData->transRec(ids[2])->region();
  ASSERT_NE(nullptr, imported);
  EXPECT_EQ(SBInvOffset{1}, imported->entry()->initialSpOffset());
  EXPECT_EQ(expectedBytecodeGuards, imported->entry()->typePreConditions());
  EXPECT_EQ(expectedUnknownChanged, imported->entry()->postConds().changed);
  ASSERT_NE(nullptr, imported->incoming());
  EXPECT_EQ((RegionDesc::BlockIdSet{ids[0]}), *imported->incoming());
  EXPECT_NE(nullptr, tc::findSrcRec(midStart));
  EXPECT_EQ(expectedRefined,
            profData->transRec(ids[0])->region()->entry()->postConds().refined);

  auto const otherImported = profData->transRec(ids[3])->region();
  ASSERT_NE(nullptr, otherImported->incoming());
  EXPECT_EQ((RegionDesc::BlockIdSet{ids[1]}), *otherImported->incoming());
  GuardedLocations const otherEntryGuards{
    {Location::Local{0}, TStr, DataTypeSpecific},
  };
  EXPECT_EQ(otherEntryGuards,
            profData->transRec(ids[1])->region()->entry()->typePreConditions());
  for (size_t i = 0; i < 2; ++i) {
    TargetProfile<DecRefProfile> const target{
      TransIDSet{ids[i]}, TransKind::Optimize, candidate.translations[i].start,
      name
    };
    ASSERT_TRUE(target.optimizing());
    EXPECT_EQ((i == 0 ? firstValue : secondValue).toDynamic(),
              target.data().toDynamic());
  }
}

TEST_F(ContProfConsumeTest, InstallsAsyncResumeProfilesSeparately) {
  auto const func = m_unit->funcs()[2];
  auto offset = instrLen(func->at(0));
  ASSERT_EQ(Op::Await, peek_op(func->at(offset)));
  offset += instrLen(func->at(offset));
  ASSERT_EQ(Op::PopC, peek_op(func->at(offset)));
  auto const key = makeContProfFuncKey(*func);
  ASSERT_TRUE(key);
  ContProfProfileRecord record;
  record.header = {*key, 1};
  record.translations = {
    {ContProfStartKind::FuncEntry, 1, 3, 500},
    {ContProfStartKind::Bytecode, static_cast<uint32_t>(offset), 3, 23},
    {ContProfStartKind::AsyncBytecode, static_cast<uint32_t>(offset), 3, 1'000'000},
  };
  auto const name = decRefProfileKey(-1);
  DecRefProfile const eagerValue{23, 20, 10, 10, 0, KindOfString};
  DecRefProfile const resumedValue{1'000'000, 900'000, 500'000, 400'000, 0,
                                 KindOfString};
  for (size_t i = 1; i < record.translations.size(); ++i) {
    auto& translation = record.translations[i];
    translation.initialSpOffset = 1;
    translation.stackTypeGuards = {{1, Type::kStr}};
    auto const target = snapshotTestTargetProfile(
      i == 1 ? eagerValue : resumedValue, name, offset
    );
    ASSERT_TRUE(target);
    translation.targetProfiles = {*target};
  }
  auto const prepared = prepareContProfStartupCandidates({record}, m_units, 1);
  ASSERT_EQ(1, prepared.candidates.size());
  auto const& candidate = prepared.candidates.front();
  ASSERT_EQ(3, candidate.translations.size());
  EXPECT_EQ((SrcKey{func, offset, ResumeMode::None}),
            candidate.translations[1].start);
  EXPECT_EQ((SrcKey{func, offset, ResumeMode::Async}),
            candidate.translations[2].start);

  auto const oldPGO = std::exchange(Cfg::Jit::PGO, true);
  SCOPE_EXIT { Cfg::Jit::PGO = oldPGO; };
  auto const previousProfData = jit::profData();
  auto const createdProfData = globalProfData() == nullptr;
  if (createdProfData) processInitProfData();
  SCOPE_EXIT {
    if (createdProfData) discardProfData();
    *rl_profData = previousProfData;
  };
  requestInitProfData();
  auto const profData = jit::profData();
  ASSERT_NE(nullptr, profData);
  auto const hadTargetProfiles = profData->targetProfile() != nullptr;
  SCOPE_EXIT {
    profData->cleanupFunc(func, {}, {});
    if (!hadTargetProfiles) profData->setTargetProfile(nullptr);
  };
  auto const installed = installContProfStartupCandidates(
    *profData, prepared.candidates
  );
  ASSERT_EQ(1, installed.size());
  auto const ids = profData->funcProfTransIDs(func);
  ASSERT_EQ(3, ids.size());
  EXPECT_EQ(500, profData->transCounter(ids[0]));
  for (size_t i = 1; i < ids.size(); ++i) {
    auto const start = candidate.translations[i].start;
    auto const region = profData->transRec(ids[i])->region();
    ASSERT_NE(nullptr, region);
    EXPECT_EQ(start, region->start());
    EXPECT_EQ(SBInvOffset{1}, region->entry()->initialSpOffset());
    EXPECT_NE(nullptr, tc::findSrcRec(start));
    EXPECT_EQ(record.translations[i].executionCount,
              profData->transCounter(ids[i]));
    TargetProfile<DecRefProfile> const target{
      TransIDSet{ids[i]}, TransKind::Optimize, start, name
    };
    ASSERT_TRUE(target.optimizing());
    EXPECT_EQ((i == 1 ? eagerValue : resumedValue).toDynamic(),
              target.data().toDynamic());
  }
}

TEST_F(ContProfConsumeTest, IncompatibleEntryDoesNotConsumeSlot) {
  m_beta.translations.front().startKind =
    ContProfStartKind::NamedParamsFuncEntry;

  auto const prepared = prepareContProfStartupCandidates(
    {m_beta, m_alpha}, m_units, 1
  );

  ASSERT_EQ(1, prepared.candidates.size());
  EXPECT_EQ(m_alphaFunc, prepared.candidates.front().func);
  EXPECT_EQ(2, prepared.recordsResolved);
}

TEST_F(ContProfConsumeTest, CapUsesFullProfileCounts) {
  m_alpha.ordering.samples = 20;
  auto const prepared = prepareContProfStartupCandidates(
    {m_alpha, m_beta}, m_units, 1
  );

  ASSERT_EQ(1, prepared.candidates.size());
  EXPECT_EQ(m_alphaFunc, prepared.candidates.front().func);
  EXPECT_EQ(1, prepared.recordsResolved);
}

TEST_F(ContProfConsumeTest, EqualHotnessUsesKeyOrder) {
  m_beta.ordering.samples = 7;

  auto const prepared = prepareContProfStartupCandidates(
    {m_beta, m_alpha}, m_units, 1
  );

  ASSERT_EQ(1, prepared.candidates.size());
  EXPECT_EQ(m_alphaFunc, prepared.candidates.front().func);
}

TEST_F(ContProfConsumeTest, ZeroCapSkipsPreparation) {
  auto const prepared = prepareContProfStartupCandidates(
    {m_alpha, m_beta}, m_units, 0
  );

  EXPECT_TRUE(prepared.candidates.empty());
  EXPECT_EQ(0, prepared.recordsResolved);
}

TEST_F(ContProfConsumeTest, InstallsAllProfilesBeforeOptimization) {
  DecRefProfile const alphaValue{7, 5, 2, 3, 0, KindOfString};
  DecRefProfile const betaValue{13, 9, 4, 5, 0, KindOfDict};
  auto const name = decRefProfileKey(0);
  auto const alphaProfile = snapshotTestTargetProfile(alphaValue, name);
  auto const betaProfile = snapshotTestTargetProfile(betaValue, name);
  ASSERT_TRUE(alphaProfile);
  ASSERT_TRUE(betaProfile);
  m_alpha.translations.front().targetProfiles = {*alphaProfile};
  m_beta.translations.front().targetProfiles = {*betaProfile};
  m_alpha.translations.front().asmSize = 128;
  m_beta.translations.front().asmSize = 64;
  m_alpha.prologues = {{1, 7, 32}, {2, 0, 16}};
  m_beta.prologues = {{0, 13, 24}};
  auto alphaPrologue = *alphaProfile;
  auto betaPrologue = *betaProfile;
  alphaPrologue.bytecodeOffset = kTargetProfilePrologueOffset;
  betaPrologue.bytecodeOffset = kTargetProfilePrologueOffset;
  m_alpha.prologues[0].targetProfiles = {alphaPrologue};
  m_alpha.prologues[1].targetProfiles = {betaPrologue};
  m_beta.prologues[0].targetProfiles = {betaPrologue};
  auto const prepared = prepareContProfStartupCandidates(
    {m_alpha, m_beta}, m_units, 2
  );
  ASSERT_EQ(2, prepared.candidates.size());

  auto const previousProfData = jit::profData();
  auto const createdProfData = globalProfData() == nullptr;
  if (createdProfData) {
    auto const oldPGO = std::exchange(Cfg::Jit::PGO, true);
    SCOPE_EXIT { Cfg::Jit::PGO = oldPGO; };
    processInitProfData();
  }
  SCOPE_EXIT {
    if (createdProfData) discardProfData();
    *rl_profData = previousProfData;
  };
  requestInitProfData();
  auto const profData = jit::profData();
  ASSERT_NE(nullptr, profData);
  auto const hadTargetProfiles = profData->targetProfile() != nullptr;
  SCOPE_EXIT {
    profData->cleanupFunc(m_alphaFunc, {}, {
      PrologueID{m_alphaFunc, 1}, PrologueID{m_alphaFunc, 2}
    });
    profData->cleanupFunc(m_betaFunc, {}, {PrologueID{m_betaFunc, 0}});
    if (!hadTargetProfiles) profData->setTargetProfile(nullptr);
  };

  auto const installed = installContProfStartupCandidates(
    *profData, prepared.candidates
  );
  ASSERT_EQ(2, installed.size());
  EXPECT_EQ(m_betaFunc, installed[0]->func);
  EXPECT_EQ(m_alphaFunc, installed[1]->func);
  auto const targetProfiles = profData->targetProfile();
  ASSERT_NE(nullptr, targetProfiles);

  std::vector<TransID> transIds;
  for (auto const candidate : installed) {
    auto const funcId = candidate->func->getFuncId();
    EXPECT_TRUE(profData->profiling(funcId));
    EXPECT_FALSE(profData->optimized(funcId));
    auto const ids = profData->funcProfTransIDs(candidate->func);
    ASSERT_EQ(1, ids.size());
    transIds.push_back(ids.front());
    auto const record = profData->transRec(ids.front());
    ASSERT_NE(nullptr, record);
    EXPECT_EQ(candidate->translations.front().start, record->srcKey());
    EXPECT_EQ(candidate->translations.front().executionCount,
              profData->transCounter(ids.front()));
    EXPECT_EQ(candidate->translations.front().asmSize, record->asmSize());

    for (auto const& expected : candidate->prologues) {
      auto const id = profData->proflogueTransId(candidate->func, expected.numArgs);
      ASSERT_NE(kInvalidTransID, id);
      EXPECT_EQ(expected.executionCount, profData->transCounter(id));
      auto const prologue = profData->transRec(id);
      ASSERT_NE(nullptr, prologue);
      EXPECT_TRUE(prologue->isProflogue());
      EXPECT_EQ(expected.asmSize, prologue->asmSize());
      EXPECT_TRUE(prologue->profCallers().empty());
      EXPECT_NE(ids.front(), id);
      TransIDSet profileIds;
      profileIds.insert(id);
      TargetProfile<DecRefProfile> const target{
        profileIds, TransKind::OptPrologue, prologue->srcKey(), name
      };
      ASSERT_TRUE(target.optimizing());
      auto const& value = candidate->func == m_alphaFunc && expected.numArgs == 1
        ? alphaValue : betaValue;
      EXPECT_EQ(value.toDynamic(), target.data().toDynamic());
    }

    auto const target = targetProfiles->get<DecRefProfile>(rds::Profile{
      static_cast<DecRefProfile*>(nullptr), ids.front(), 0, name
    });
    ASSERT_NE(nullptr, target);
    auto const& expected = candidate->func == m_alphaFunc
      ? alphaValue : betaValue;
    EXPECT_EQ(expected.toDynamic(), target->toDynamic());
  }
  EXPECT_NE(transIds[0], transIds[1]);

  auto const numTransRecs = profData->numTransRecs();
  EXPECT_TRUE(installContProfStartupCandidates(
    *profData, prepared.candidates
  ).empty());
  EXPECT_EQ(numTransRecs, profData->numTransRecs());
  for (size_t i = 0; i < installed.size(); ++i) {
    TransIDVec const expected{transIds[i]};
    EXPECT_EQ(expected,
              profData->funcProfTransIDs(installed[i]->func));
    EXPECT_FALSE(profData->optimized(installed[i]->func->getFuncId()));
  }
}

void ContProfConsumeTest::checkReuse(double probability, bool captureEnabled) {
  DecRefProfile const value{13, 9, 4, 5, 0, KindOfDict};
  auto const name = decRefProfileKey(0);
  auto const target = snapshotTestTargetProfile(value, name);
  ASSERT_TRUE(target);
  m_beta.translations.front().targetProfiles = {*target};

  auto stale = m_alpha;
  stale.header.funcKey.bytecodeUnitHash = SHA1{uint64_t{2}};
  stale.translations.front().executionCount = 100;
  stale.ordering.samples = 100;
  auto invalid = m_alpha;
  invalid.translations.front().regionLength = 0;
  invalid.translations.front().executionCount = 50;
  invalid.ordering.samples = 50;
  std::vector<ContProfProfileRecord> records{stale, invalid, m_beta};
  std::sort(records.begin(), records.end(), [](auto const& a, auto const& b) {
    return a.header.funcKey < b.header.funcKey;
  });
  auto const prepared = prepareContProfStartupCandidates(records, m_units, 1);
  ASSERT_EQ(1, prepared.candidates.size());
  ASSERT_EQ(m_betaFunc, prepared.candidates.front().func);

  folly::test::TemporaryDirectory directory{"cont-prof-refresh"};
  auto const oldServerMode = std::exchange(Cfg::Server::Mode, true);
  auto const oldCaptureEnabled =
    std::exchange(Cfg::Jit::ContProfCaptureEnabled, captureEnabled);
  auto const oldProbability =
    std::exchange(Cfg::Jit::ContProfReuseProbability, probability);
  auto const oldInterval = std::exchange(
    Cfg::Jit::ContProfCheckpointIntervalSeconds, uint32_t{3600}
  );
  auto const oldDirectory = std::exchange(
    Cfg::Jit::ContProfCheckpointDirectory, directory.path().native()
  );
  SCOPE_EXIT {
    Cfg::Server::Mode = oldServerMode;
    Cfg::Jit::ContProfCaptureEnabled = oldCaptureEnabled;
    Cfg::Jit::ContProfReuseProbability = oldProbability;
    Cfg::Jit::ContProfCheckpointIntervalSeconds = oldInterval;
    Cfg::Jit::ContProfCheckpointDirectory = oldDirectory;
  };

  auto const previousProfData = jit::profData();
  auto const createdProfData = globalProfData() == nullptr;
  if (createdProfData) {
    auto const oldPGO = std::exchange(Cfg::Jit::PGO, true);
    SCOPE_EXIT { Cfg::Jit::PGO = oldPGO; };
    processInitProfData();
  }
  SCOPE_EXIT {
    if (createdProfData) discardProfData();
    *rl_profData = previousProfData;
  };
  requestInitProfData();
  auto const profData = jit::profData();
  ASSERT_NE(nullptr, profData);
  auto const hadTargetProfiles = profData->targetProfile() != nullptr;
  SCOPE_EXIT {
    profData->cleanupFunc(m_alphaFunc, {}, {});
    profData->cleanupFunc(m_betaFunc, {}, {});
    if (!hadTargetProfiles) profData->setTargetProfile(nullptr);
  };

  startContProfCheckpointWriter();
  SCOPE_EXIT { stopContProfCheckpointWriter(); };
  ASSERT_EQ(captureEnabled, contProfActive());

  auto const beforeBudget = profData->profilingBCSize();
  auto const beforeTranslations = profData->numTransRecs();
  auto const beforeTargets = ServiceData::exportCounterByKey(
    "jit.cprof.target.install.attempts"
  ).value_or(0);
  auto const beforeRefresh = ServiceData::exportCounterByKey(
    "jit.cprof.startup.refresh_selected"
  ).value_or(0);

  auto const installed = installContProfStartupCandidates(
    *profData, prepared.candidates, records
  );

  auto const refresh = captureEnabled && probability == 0.0;
  EXPECT_EQ(refresh ? 0 : 1, installed.size());
  EXPECT_EQ(beforeBudget + (refresh ? 0 : m_betaFunc->bclen()),
            profData->profilingBCSize());
  EXPECT_EQ(beforeTranslations + (refresh ? 0 : 1), profData->numTransRecs());
  EXPECT_EQ(beforeTargets + (refresh ? 0 : 1),
    ServiceData::exportCounterByKey(
      "jit.cprof.target.install.attempts"
    ).value_or(0)
  );
  EXPECT_EQ(beforeRefresh + (refresh ? 1 : 0),
    ServiceData::exportCounterByKey(
      "jit.cprof.startup.refresh_selected"
    ).value_or(0)
  );
  EXPECT_FALSE(profData->profiling(m_alphaFunc));
  EXPECT_TRUE(profData->funcProfTransIDs(m_alphaFunc).empty());
  EXPECT_FALSE(profData->optimized(m_betaFunc->getFuncId()));
  EXPECT_EQ(!refresh, profData->profiling(m_betaFunc));
  auto const ids = profData->funcProfTransIDs(m_betaFunc);
  if (refresh) {
    EXPECT_TRUE(ids.empty());
  } else {
    ASSERT_EQ(1, ids.size());
    EXPECT_EQ(13, profData->transCounter(ids.front()));
    ASSERT_NE(nullptr, profData->targetProfile());
    auto const restored = profData->targetProfile()->get<DecRefProfile>(
      rds::Profile{static_cast<DecRefProfile*>(nullptr), ids.front(), 0, name}
    );
    ASSERT_NE(nullptr, restored);
    EXPECT_EQ(value.toDynamic(), restored->toDynamic());
  }

  std::vector<ContProfProfileRecord> retained;
  for (auto const& record : snapshotContProfProfileRecords()) {
    if (record.header.funcKey.resolutionUnitPath ==
        m_beta.header.funcKey.resolutionUnitPath) {
      retained.push_back(record);
    }
  }
  auto const expected = captureEnabled
    ? std::vector<ContProfProfileRecord>{m_beta}
    : std::vector<ContProfProfileRecord>{};
  EXPECT_EQ(expected, retained);
}

TEST_F(ContProfConsumeTest, ZeroReuseProbabilityRetainsWithoutInstallingProfiles) {
  checkReuse(0.0, true);
}

TEST_F(ContProfConsumeTest, FullReuseProbabilityRetainsAndInstallsProfiles) {
  checkReuse(1.0, true);
}

TEST_F(ContProfConsumeTest, InactiveCaptureIgnoresReuseProbability) {
  checkReuse(0.0, false);
}

TEST_F(ContProfConsumeTest, RejectsUnrelatedProfDataWithoutInstalling) {
  auto const prepared = prepareContProfStartupCandidates(
    {m_alpha, m_beta}, m_units, 2
  );
  ASSERT_EQ(2, prepared.candidates.size());
  ProfData unrelated;

  EXPECT_TRUE(installContProfStartupCandidates(
    unrelated, prepared.candidates
  ).empty());

  EXPECT_EQ(0, unrelated.numTransRecs());
  EXPECT_EQ(nullptr, unrelated.targetProfile());
  for (auto const func : {m_alphaFunc, m_betaFunc}) {
    EXPECT_FALSE(unrelated.profiling(func));
    EXPECT_TRUE(unrelated.funcProfTransIDs(func).empty());
  }
}

// The returned guard destroys the repo.
[[nodiscard]] auto installTestRepo(
  const std::string& repoPath,
  const std::vector<const UnitEmitter*>& units
) {
  {
    RepoFileBuilder builder{repoPath};
    RepoAutoloadMapBuilder autoload;
    for (auto const unit : units) {
      autoload.addUnit(*unit);
      builder.add(*unit);
    }
    builder.finish(
      RepoGlobalData{}, autoload, RepoOptions::defaults().packageInfo()
    );
  }
  RepoFile::init(repoPath);
  auto repo = folly::makeGuard([] { RepoFile::destroy(); });
  RepoFile::loadGlobalTables();
  AutoloadHandler::s_instance->requestShutdown();
  AutoloadHandler::s_instance->requestInit();
  return repo;
}

enum class ConstantDependency {
  Direct,
  CallTarget,
};

void optimizeBeforePersistentConstantUnitLoads(
  ConstantDependency dependency,
  int numWorkers
) {
  folly::test::TemporaryDirectory directory{"cont-prof-constant"};
  auto const root = directory.path().native() + "/";
  auto const callerPath = root + "caller.php";
  auto const calleePath = root + "callee.php";
  auto const constantPath = root + "constant.php";
  auto const name = makeStaticString("CONT_PROF_CONSUME_CONSTANT_83D6E9A1");
  auto const oldSourceRoot = std::exchange(Cfg::Server::SourceRoot, root);
  auto const oldRepoAuthoritative =
    std::exchange(Cfg::Repo::Authoritative, true);
  auto const oldPGO = std::exchange(Cfg::Jit::PGO, true);
  auto const oldMaxUnitLoaderThreads =
    std::exchange(Cfg::Jit::MaxUnitLoaderThreads, numWorkers);
  SCOPE_EXIT {
    Cfg::Server::SourceRoot = oldSourceRoot;
    Cfg::Repo::Authoritative = oldRepoAuthoritative;
    Cfg::Jit::PGO = oldPGO;
    Cfg::Jit::MaxUnitLoaderThreads = oldMaxUnitLoaderThreads;
  };

  constexpr auto directHhas = R"HHAS(
.function N cont_prof_consume_constant_caller_83d6e9a1() {
  CnsE "CONT_PROF_CONSUME_CONSTANT_83D6E9A1"
  RetC None
}
)HHAS";
  constexpr auto callHhas = R"HHAS(
.function N cont_prof_consume_constant_caller_83d6e9a1() {
  NullUninit
  NullUninit
  ResolveFunc "cont_prof_consume_constant_callee_83d6e9a1"
  FCallFunc <> 0 1 "" "" $ - ""
  RetC None
}
)HHAS";
  auto const throughCallTarget = dependency == ConstantDependency::CallTarget;
  auto const emitter = assemble_string(
    throughCallTarget ? callHhas : directHhas,
    callerPath.c_str(),
    SHA1{"8888888888888888888888888888888888888888"},
    nullptr,
    RepoOptions::defaults().packageInfo(),
    UnitEmitterAttributes::defaults(),
    false
  );
  ASSERT_NE(nullptr, emitter);
  ASSERT_FALSE(emitter->m_fatalUnit);
  emitter->m_sn = 0;
  constexpr auto calleeHhas = R"HHAS(
.function N cont_prof_consume_constant_callee_83d6e9a1() {
  CnsE "CONT_PROF_CONSUME_CONSTANT_83D6E9A1"
  RetC None
}
)HHAS";
  auto const calleeEmitter = assemble_string(
    calleeHhas,
    calleePath.c_str(),
    SHA1{"7777777777777777777777777777777777777777"},
    nullptr,
    RepoOptions::defaults().packageInfo(),
    UnitEmitterAttributes::defaults(),
    false
  );
  ASSERT_NE(nullptr, calleeEmitter);
  ASSERT_FALSE(calleeEmitter->m_fatalUnit);
  calleeEmitter->m_sn = 2;
  auto const constantEmitter = assemble_string(
    "",
    constantPath.c_str(),
    SHA1{"9999999999999999999999999999999999999999"},
    nullptr,
    RepoOptions::defaults().packageInfo(),
    UnitEmitterAttributes::defaults(),
    false
  );
  ASSERT_NE(nullptr, constantEmitter);
  ASSERT_FALSE(constantEmitter->m_fatalUnit);
  constantEmitter->m_sn = 1;
  Constant constant;
  constant.name = name;
  constant.val = make_tv<KindOfInt64>(42);
  constant.attrs = AttrPersistent;
  constantEmitter->addConstant(constant);

  std::vector<const UnitEmitter*> repoUnits{
    emitter.get(), constantEmitter.get()
  };
  if (throughCallTarget) repoUnits.push_back(calleeEmitter.get());
  auto const repo = installTestRepo(
    (directory.path() / "test.hhbc").native(), repoUnits
  );
  ASSERT_NE(nullptr, AutoloadHandler::s_instance->getAutoloadMap());
  ASSERT_EQ(throughCallTarget ? 3 : 2, RepoFile::numUnits());
  auto const constantSymbols =
    RepoFile::findUnitSymbols(makeStaticString(constantPath));
  ASSERT_NE(nullptr, constantSymbols);
  ASSERT_EQ(1, constantSymbols->size());
  EXPECT_EQ(name, constantSymbols->front().first);
  EXPECT_EQ(RepoSymbolType::CONSTANT, constantSymbols->front().second);

  auto const unit = lookupUnit(
    makeStaticString(callerPath), "", nullptr, nullptr, false
  );
  ASSERT_NE(nullptr, unit);
  unit->merge();
  ASSERT_EQ(1, unit->funcs().size());
  auto const func = unit->funcs().front();
  ASSERT_FALSE(rds::isHandleBound(lookupCnsHandle(name)));

  auto const key = makeContProfFuncKey(*func);
  ASSERT_TRUE(key);
  ContProfProfileRecord record;
  record.header = {*key, 1};
  record.translations = {{ContProfStartKind::FuncEntry, 0, 3, 7}};
  Func* callee{nullptr};
  if (throughCallTarget) {
    auto const calleeUnit = lookupUnit(
      makeStaticString(calleePath), "", nullptr, nullptr, false
    );
    ASSERT_NE(nullptr, calleeUnit);
    calleeUnit->merge();
    ASSERT_EQ(1, calleeUnit->funcs().size());
    callee = calleeUnit->funcs().front();
    auto const calleeKey = makeContProfFuncKey(*callee);
    ASSERT_TRUE(calleeKey);

    Offset callOffset = 0;
    for (int i = 0; i < 3; ++i) callOffset += instrLen(func->at(callOffset));
    ASSERT_EQ(Op::FCallFunc, peek_op(func->at(callOffset)));
    CallTargetProfile target{};
    target.report(callee);
    auto const snapshot = snapshotTestTargetProfile(
      target, callTargetProfileKey(), callOffset
    );
    ASSERT_TRUE(snapshot);
    // End this profile block at the call, before the nonempty-stack return.
    record.translations.front().regionLength = 5;
    record.translations.front().targetProfiles = {*snapshot};
  }
  ASSERT_FALSE(rds::isHandleBound(lookupCnsHandle(name)));
  auto const loadedBefore = snapshotContProfLoadedUnits();
  EXPECT_NE(loadedBefore.end(), std::find(
    loadedBefore.begin(), loadedBefore.end(), "caller.php"
  ));
  EXPECT_EQ(loadedBefore.end(), std::find(
    loadedBefore.begin(), loadedBefore.end(), "constant.php"
  ));

  std::vector<std::string> savedUnits{"caller.php", "constant.php"};
  if (throughCallTarget) savedUnits.push_back("callee.php");
  std::sort(savedUnits.begin(), savedUnits.end());
  auto const checkpointPath = root + "jit.cprof";
  ASSERT_TRUE(writeContProfCheckpointFile(checkpointPath, {record}, savedUnits));
  auto const input = readContProfCheckpointDirectory(directory.path().native());
  ASSERT_TRUE(input);
  EXPECT_EQ(1, input->filesRead);
  EXPECT_EQ(std::vector<ContProfProfileRecord>{record}, input->records);
  EXPECT_EQ(savedUnits, input->unitPaths);
  ASSERT_FALSE(rds::isHandleBound(lookupCnsHandle(name)));

  auto const prepared = prepareContProfStartupCandidates(
    input->records, 1, input->unitPaths
  );
  ASSERT_EQ(1, prepared.candidates.size());
  ASSERT_NE(nullptr, Constant::lookupPersistent(name));
  auto const loadedAfter = snapshotContProfLoadedUnits();
  auto const provider = std::find(
    loadedAfter.begin(), loadedAfter.end(), "constant.php"
  );
  EXPECT_NE(loadedAfter.end(), provider);
  if (throughCallTarget) {
    auto const& targets = prepared.candidates.front().translations.front()
      .targetProfiles;
    ASSERT_EQ(1, targets.size());
    ASSERT_NE(nullptr, targets.front().callTarget);
    auto const choices = targets.front().callTarget->choose();
    ASSERT_EQ(1, choices.size());
    EXPECT_EQ(callee, choices.front().func);
  }

  auto const previousProfData = jit::profData();
  auto const createdProfData = globalProfData() == nullptr;
  if (createdProfData) processInitProfData();
  SCOPE_EXIT {
    if (createdProfData) discardProfData();
    *rl_profData = previousProfData;
  };
  requestInitProfData();
  auto const profData = jit::profData();
  ASSERT_NE(nullptr, profData);
  auto const hadTargetProfiles = profData->targetProfile() != nullptr;
  SCOPE_EXIT {
    profData->cleanupFunc(func, {}, {});
    if (callee) profData->cleanupFunc(callee, {}, {});
    if (!hadTargetProfiles) profData->setTargetProfile(nullptr);
  };

  auto const installed = installContProfStartupCandidates(
    *profData, prepared.candidates
  );
  ASSERT_EQ(1, installed.size());
  if (callee) EXPECT_TRUE(profData->funcProfTransIDs(callee).empty());
  {
    VMProtect protect;
    LeaseHolder lease{func, TransKind::Optimize, true};
    ASSERT_TRUE(lease);
    profData->setOptimized(func->getFuncId());
    mcgen::optimizeFunc(func);
  }
  auto const srcRec = tc::findSrcRec(
    installed.front()->translations.front().start
  );
  ASSERT_NE(nullptr, srcRec);
  ASSERT_NE(0, srcRec->numTrans());
  auto const handle = lookupCnsHandle(name);
  ASSERT_FALSE(rds::isHandleBound(handle) && rds::isNormalHandle(handle));

  ASSERT_TRUE(RID().getJit());
  ASSERT_TRUE(rds::local::tcCheck());
  for (int i = 0; i < 2; ++i) {
    auto const result = Variant::attach(g_context->invokeFuncFew(
      func, nullptr, 0, nullptr, nullptr, RuntimeCoeffects::fixme(), false
    ));
    ASSERT_TRUE(result.isInteger());
    EXPECT_EQ(42, result.toInt64());
    auto const value = Constant::lookup(name);
    ASSERT_EQ(KindOfInt64, value.m_type);
    EXPECT_EQ(42, value.m_data.num);
    EXPECT_NE(nullptr, Constant::lookupPersistent(name));
  }
}

template<class F>
void runRepoTest(F test) {
  auto const oldDeathTestStyle = GTEST_FLAG_GET(death_test_style);
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  SCOPE_EXIT { GTEST_FLAG_SET(death_test_style, oldDeathTestStyle); };
  // The repo autoload map is process-global and can only be installed once.
  ASSERT_EXIT({
    std::thread{[&] {
      HphpSessionAndThread session{Treadmill::SessionKind::UnitTests};
      test();
    }}.join();
    auto const result = testing::UnitTest::GetInstance()
      ->current_test_info()->result();
    for (int i = 0; i < result->total_part_count(); ++i) {
      auto const& part = result->GetTestPartResult(i);
      if (!part.failed()) continue;
      std::fprintf(
        stderr, "%s:%d\n%s\n",
        part.file_name() ? part.file_name() : "unknown",
        part.line_number(), part.message()
      );
    }
    std::fflush(stderr);
    std::_Exit(testing::Test::HasFailure() ? 1 : 0);
  }, testing::ExitedWithCode(0), "");
}

TEST(ContProfConsume, ReplayedBuiltinProfileEnablesCFGInlining) {
  runRepoTest([] {
    auto const builtin = Func::lookup(makeStaticString("strrev"));
    ASSERT_NE(nullptr, builtin);
    ASSERT_TRUE(builtin->isCPPBuiltin());
    ASSERT_EQ(1, builtin->numFuncEntryInputs());
    auto const entry = SrcKey{builtin, 1, false, SrcKey::FuncEntryTag{}};
    int length = 0;
    for (auto sk = entry; ; sk.advance()) {
      ASSERT_TRUE(sk.anyFuncEntry() || builtin->contains(sk.offset()));
      ++length;
      if (!sk.anyFuncEntry() && sk.op() == Op::NativeImpl) break;
    }
    GuardedLocations const guards{
      {Location::Local{0}, TStr, DataTypeSpecific},
    };
    ProfData source;
    source.resetCounters(100);
    auto region = std::make_shared<RegionDesc>();
    auto const block = region->addBlock(entry, length, SBInvOffset{0});
    block->addPreCondition(guards.front());
    auto const sourceId = source.allocTransID();
    source.addTransProfile(sourceId, region, PostConditions{}, 64);
    *source.transCounterAddr(sourceId) = source.counterDefault() - 37;
    auto const captured = snapshotContProfProfileRecord(source, *builtin);
    ASSERT_TRUE(captured);
    auto const bytes = serializeContProfProfileRecord(*captured);
    ASSERT_TRUE(bytes);
    auto const decoded = deserializeContProfProfileRecord(
      folly::ByteRange{bytes->data(), bytes->size()}
    );
    ASSERT_TRUE(decoded);
    EXPECT_EQ(*captured, *decoded);
    auto const prepared = prepareContProfStartupCandidates(
      {*decoded}, {{decoded->header.funcKey.resolutionUnitPath, builtin->unit()}},
      1
    );
    ASSERT_EQ(1, prepared.candidates.size());
    EXPECT_EQ(builtin, prepared.candidates.front().func);

    constexpr auto hhas = R"HHAS(
.function N cont_prof_builtin_caller_f2514fc8(N $value) {
  NullUninit
  NullUninit
  CGetL $value
  FCallFuncD <> 1 1 "" "" $ - "" "strrev"
  RetC None
}
)HHAS";
    auto const emitter = assemble_string(
      hhas, "hphp/runtime/test/cont-prof-builtin-caller.php", SHA1{uint64_t{8}},
      nullptr, RepoOptions::defaults().packageInfo(),
      UnitEmitterAttributes::defaults(), false
    );
    ASSERT_NE(nullptr, emitter);
    ASSERT_FALSE(emitter->m_fatalUnit);
    std::unique_ptr<Unit, DestroyTestUnit> callerUnit{
      emitter->create().release()
    };
    auto callerSk = SrcKey{callerUnit->funcs().front(), 0, ResumeMode::None};
    for (int i = 0; i < 3; ++i) callerSk.advance();
    ASSERT_EQ(Op::FCallFuncD, callerSk.op());

    auto const oldPGO = std::exchange(Cfg::Jit::PGO, true);
    auto const oldCallBuiltin = std::exchange(Cfg::Eval::EnableCallBuiltin, true);
    SCOPE_EXIT {
      Cfg::Jit::PGO = oldPGO;
      Cfg::Eval::EnableCallBuiltin = oldCallBuiltin;
    };
    auto const previousProfData = jit::profData();
    auto const createdProfData = globalProfData() == nullptr;
    if (createdProfData) processInitProfData();
    SCOPE_EXIT {
      if (createdProfData) discardProfData();
      *rl_profData = previousProfData;
    };
    requestInitProfData();
    auto const profData = jit::profData();
    ASSERT_NE(nullptr, profData);
    auto const hadTargetProfiles = profData->targetProfile() != nullptr;
    SCOPE_EXIT {
      profData->cleanupFunc(builtin, {}, {});
      if (!hadTargetProfiles) profData->setTargetProfile(nullptr);
    };

    IRUnit irUnit{TransContext{TransIDSet{}, 0, TransKind::Optimize, callerSk}};
    irgen::IRGS env{irUnit, nullptr, 100, nullptr};
    EXPECT_EQ(nullptr, selectCalleeRegion(
      env, entry, TNullptr, callerSk, false, {TStr}
    ).region());

    auto const installed = installContProfStartupCandidates(
      *profData, prepared.candidates
    );
    ASSERT_EQ(1, installed.size());
    auto const ids = profData->funcProfTransIDs(builtin);
    ASSERT_EQ(1, ids.size());
    EXPECT_EQ(37, profData->transCounter(ids.front()));
    EXPECT_EQ(guards,
              profData->transRec(ids.front())->region()->entry()
                ->typePreConditions());

    auto const selected = selectCalleeRegion(
      env, entry, TNullptr, callerSk, false, {TStr}
    );
    ASSERT_NE(nullptr, selected.region());
    EXPECT_EQ(ids.front(), selected.region()->entry()->profTransID());
    EXPECT_EQ(Op::NativeImpl, selected.region()->lastSrcKey().op());
    int cost = 0;
    EXPECT_TRUE(shouldInline(env, callerSk, builtin, selected, cost));
  });
}

TEST(ContProfConsume, OptimizationBeforePersistentConstantUnitLoads) {
  runRepoTest([] {
    optimizeBeforePersistentConstantUnitLoads(ConstantDependency::Direct, 1);
  });
}

TEST(ContProfConsume, PreparesConstantFromCallTargetWithoutCalleeRecord) {
  runRepoTest([] {
    optimizeBeforePersistentConstantUnitLoads(
      ConstantDependency::CallTarget, 1
    );
  });
}

TEST(ContProfConsume, ParallelPreloadPreservesCallTargetConstantDependency) {
  runRepoTest([] {
    optimizeBeforePersistentConstantUnitLoads(
      ConstantDependency::CallTarget, 4
    );
  });
}

void prepareStartupUnits(int numWorkers) {
  folly::test::TemporaryDirectory directory{"cont-prof-unit-preload"};
  auto const root = directory.path().native() + "/";
  auto const oldSourceRoot = std::exchange(Cfg::Server::SourceRoot, root);
  auto const oldRepoAuthoritative =
    std::exchange(Cfg::Repo::Authoritative, true);
  auto const oldMaxUnitLoaderThreads =
    std::exchange(Cfg::Jit::MaxUnitLoaderThreads, numWorkers);
  SCOPE_EXIT {
    Cfg::Server::SourceRoot = oldSourceRoot;
    Cfg::Repo::Authoritative = oldRepoAuthoritative;
    Cfg::Jit::MaxUnitLoaderThreads = oldMaxUnitLoaderThreads;
  };

  std::vector<std::unique_ptr<UnitEmitter>> emitters;
  std::vector<ContProfProfileRecord> records;
  for (auto const name : {"alpha", "beta", "builtin"}) {
    auto const systemlib = std::string_view{name} == "builtin";
    auto const path = systemlib
      ? "/:cont-prof-preload-9eb703aa.php" : std::string{name} + ".php";
    auto const funcName = std::string{"cont_prof_preload_9eb703aa_"} + name;
    auto const hhas = std::string{".function "} +
      (systemlib ? "[builtin persistent] " : "") + "N " + funcName +
      "() {\n  Null\n  RetC None\n}\n";
    auto const extension = systemlib ? ExtensionRegistry::get("core") : nullptr;
    if (systemlib) ASSERT_NE(nullptr, extension);
    auto emitter = assemble_string(
      hhas.c_str(), (systemlib ? path : root + path).c_str(),
      SHA1{uint64_t{emitters.size() + 1}}, extension,
      RepoOptions::defaults().packageInfo(),
      UnitEmitterAttributes::defaults(), false
    );
    ASSERT_NE(nullptr, emitter);
    ASSERT_FALSE(emitter->m_fatalUnit);
    emitter->m_sn = emitters.size();
    ContProfProfileRecord record;
    record.header = {{
      path, std::nullopt, emitter->bcSha1(), funcName,
      std::nullopt, std::nullopt
    }, 1};
    record.translations = {{
      ContProfStartKind::FuncEntry, 0, 2, 10 * (emitters.size() + 1)
    }};
    record.ordering.samples = 10 * (emitters.size() + 1);
    records.push_back(std::move(record));
    emitters.push_back(std::move(emitter));
  }

  auto const constantName = makeStaticString("CONT_PROF_PRELOAD_9EB703AA");
  auto constantEmitter = assemble_string(
    "", (root + "constant.php").c_str(), SHA1{uint64_t{3}}, nullptr,
    RepoOptions::defaults().packageInfo(),
    UnitEmitterAttributes::defaults(), false
  );
  ASSERT_NE(nullptr, constantEmitter);
  ASSERT_FALSE(constantEmitter->m_fatalUnit);
  constantEmitter->m_sn = emitters.size();
  Constant constant;
  constant.name = constantName;
  constant.val = make_tv<KindOfInt64>(42);
  constant.attrs = AttrPersistent;
  constantEmitter->addConstant(constant);
  emitters.push_back(std::move(constantEmitter));

  auto fatalEmitter = createFatalUnit(
    makeStaticString(root + "fatal.php"), SHA1{uint64_t{4}},
    FatalOp::Parse, "cont-prof preload test merge failure"
  );
  fatalEmitter->m_sn = emitters.size();
  emitters.push_back(std::move(fatalEmitter));
  for (auto const path : {"missing.php", "fatal.php"}) {
    auto record = records.front();
    record.header.funcKey.resolutionUnitPath = path;
    record.translations.front().executionCount = 10 * (records.size() + 1);
    record.ordering.samples = 10 * (records.size() + 1);
    records.push_back(std::move(record));
  }

  std::vector<const UnitEmitter*> repoUnits;
  for (auto const& emitter : emitters) repoUnits.push_back(emitter.get());
  auto const repo = installTestRepo(root + "test.hhbc", repoUnits);
  ASSERT_NE(nullptr, AutoloadHandler::s_instance->getAutoloadMap());

  auto const counter = [](const char* name) {
    return ServiceData::exportCounterByKey(
      std::string{"jit.cprof.startup."} + name
    ).value_or(0);
  };
  auto const loadFailures = counter("unit_load_failures");
  auto const mergeFailures = counter("unit_merge_failures");
  auto const missingUnits = counter("rejected.missing_unit");
  auto const prepared = prepareContProfStartupCandidates(
    records, 3, {"constant.php", "constant.php", "fatal.php", "missing.php"}
  );
  EXPECT_EQ(6, prepared.unitsRequested);
  EXPECT_EQ(4, prepared.unitsReady);
  EXPECT_EQ(3, prepared.recordsResolved);
  EXPECT_EQ(loadFailures + 1, counter("unit_load_failures"));
  EXPECT_EQ(mergeFailures + 1, counter("unit_merge_failures"));
  EXPECT_EQ(missingUnits + 2, counter("rejected.missing_unit"));
  ASSERT_EQ(3, prepared.candidates.size());
  for (size_t i = 0; i < prepared.candidates.size(); ++i) {
    auto const& record = records[2 - i];
    auto const func = prepared.candidates[i].func;
    EXPECT_EQ(record.header.funcKey, makeContProfFuncKey(*func));
    EXPECT_EQ(func, Func::lookup(
      makeStaticString(record.header.funcKey.functionName)
    ));
    ASSERT_EQ(1, prepared.candidates[i].translations.size());
    EXPECT_EQ(record.functionExecutions(),
              prepared.candidates[i].translations.front().executionCount);
  }
  EXPECT_TRUE(prepared.candidates.front().func->isBuiltin());
  auto const value = Constant::lookupPersistent(constantName);
  ASSERT_NE(nullptr, value);
  ASSERT_EQ(KindOfInt64, value->m_type);
  EXPECT_EQ(42, value->m_data.num);
}

struct ContProfUnitPreloadTest : testing::TestWithParam<int> {};

TEST_P(ContProfUnitPreloadTest, PreservesCandidatesAcrossUnitFailures) {
  auto const numWorkers = GetParam();
  runRepoTest([&] { prepareStartupUnits(numWorkers); });
}

INSTANTIATE_TEST_SUITE_P(
  WorkerCounts, ContProfUnitPreloadTest, testing::Values(1, 4)
);

void checkCapturedDirectCallers(ProfData& profData, Func* callee, Func* caller) {
  auto const entry = SrcKey{callee, 0, false, SrcKey::FuncEntryTag{}};
  auto const srcRec = tc::findSrcRec(entry);
  ASSERT_NE(nullptr, srcRec);
  std::vector<std::pair<TCA, TransID>> calls;
  uint64_t expectedCount = 0;
  {
    auto lock = srcRec->readlock();
    for (auto const& branch : srcRec->incomingBranches()) {
      if (branch.type() != IncomingBranch::Tag::CALL) continue;
      auto const id = profData.jmpTransID(branch.toSmash());
      ASSERT_NE(kInvalidTransID, id);
      auto const record = profData.transRec(id);
      ASSERT_NE(nullptr, record);
      ASSERT_TRUE(record->isProfile());
      ASSERT_EQ(caller, record->func());
      ASSERT_GT(profData.transCounter(id), 0);
      expectedCount += profData.transCounter(id);
      calls.emplace_back(branch.toSmash(), id);
    }
  }
  ASSERT_EQ(2, calls.size());
  auto const key = makeContProfFuncKey(*caller);
  ASSERT_TRUE(key);
  ContProfCaptureStats stats;
  auto const captured = snapshotContProfProfileRecord(
    profData, *callee, nullptr, &stats
  );
  ASSERT_TRUE(captured);
  std::vector<ContProfCaller> const expected{{*key, expectedCount}};
  EXPECT_EQ(expected, captured->callers);
  EXPECT_EQ(2, stats.entryCallerSites);
  EXPECT_EQ(0, stats.prologueCallerSites);
  EXPECT_EQ(2, stats.retainedCallerSites);
  EXPECT_EQ(1, stats.callerEdges);

  auto const oldReusableTC = std::exchange(Cfg::Eval::EnableReusableTC, false);
  SCOPE_EXIT { Cfg::Eval::EnableReusableTC = oldReusableTC; };
  ASSERT_GT(callee->numPositionalParams(), 1);
  auto const unprofiledEntry = SrcKey{
    callee, 1, false, SrcKey::FuncEntryTag{}
  };
  ASSERT_NE(entry, unprofiledEntry);
  for (auto const id : profData.funcProfTransIDs(callee)) {
    ASSERT_NE(unprofiledEntry, profData.transRec(id)->srcKey());
  }
  ASSERT_TRUE(tc::createSrcRec(unprofiledEntry, SBInvOffset{0}));
  auto const unprofiledSrcRec = tc::findSrcRec(unprofiledEntry);
  ASSERT_NE(nullptr, unprofiledSrcRec);
  ASSERT_EQ(0, unprofiledSrcRec->numTrans());

  auto const prologueId = profData.proflogueTransId(callee, 0);
  ASSERT_NE(kInvalidTransID, prologueId);
  auto const prologue = profData.transRec(prologueId);
  auto const callerId = calls.front().second;
  auto const oldCounter = *profData.transCounterAddr(callerId);
  auto const target = srcRec->getTopTranslation();
  ASSERT_NE(nullptr, target);
  TCA address = target;
  auto const addressKey = reinterpret_cast<TCA>(&address);
  SCOPE_EXIT {
    *profData.transCounterAddr(callerId) = oldCounter;
    for (auto const& [site, id] : calls) profData.setJmpTransID(site, id);
    profData.clearJmpTransID(addressKey);
    {
      auto lock = prologue->lockCallerList();
      prologue->removeMainCaller(calls[0].first);
    }
    unprofiledSrcRec->removeIncomingBranch(calls[1].first);
    unprofiledSrcRec->removeIncomingBranch(addressKey);
    auto codeLock = tc::lockCode();
    auto metadataLock = tc::lockMetadata();
    auto lock = srcRec->writelock();
    srcRec->chainFrom(IncomingBranch::callFrom(calls[1].first), target);
  };

  // One call is visible only through an entry which has never been profiled.
  srcRec->removeIncomingBranch(calls[1].first);
  {
    auto codeLock = tc::lockCode();
    auto metadataLock = tc::lockMetadata();
    auto lock = unprofiledSrcRec->writelock();
    unprofiledSrcRec->chainFrom(IncomingBranch::callFrom(calls[1].first), target);
    unprofiledSrcRec->chainFrom(IncomingBranch::addr(&address), target);
  }
  for (auto const& [site, _] : calls) profData.setJmpTransID(site, callerId);
  profData.setJmpTransID(addressKey, callerId);
  *profData.transCounterAddr(callerId) = profData.counterDefault() - 7;
  {
    auto lock = prologue->lockCallerList();
    prologue->addMainCaller(calls[0].first);
  }
  auto const deduplicated = snapshotContProfProfileRecord(
    profData, *callee, nullptr, &stats
  );
  ASSERT_TRUE(deduplicated);
  std::vector<ContProfCaller> const twoSites{{*key, 14}};
  EXPECT_EQ(twoSites, deduplicated->callers);
  EXPECT_EQ(2, stats.entryCallerSites);
  EXPECT_EQ(1, stats.prologueCallerSites);
  EXPECT_EQ(1, stats.duplicateCallerSites);
  EXPECT_EQ(2, stats.retainedCallerSites);
  EXPECT_EQ(1, stats.callerEdges);

  profData.clearJmpTransID(calls[0].first);
  profData.setJmpTransID(calls[1].first, prologueId);
  auto const filtered = snapshotContProfProfileRecord(
    profData, *callee, nullptr, &stats
  );
  ASSERT_TRUE(filtered);
  EXPECT_TRUE(filtered->callers.empty());
  EXPECT_EQ(1, stats.unmappedCallers);
  EXPECT_EQ(1, stats.nonProfileCallers);
  EXPECT_EQ(0, stats.retainedCallerSites);

  profData.setJmpTransID(calls[0].first, callerId);
  *profData.transCounterAddr(callerId) = profData.counterDefault();
  auto const zero = snapshotContProfProfileRecord(
    profData, *callee, nullptr, &stats
  );
  ASSERT_TRUE(zero);
  EXPECT_TRUE(zero->callers.empty());
  EXPECT_EQ(1, stats.zeroCountCallers);
}

void checkCapturedCallStackPostconditions(ProfData& profData, Func* caller) {
  std::vector<TransID> callIds;
  size_t omittedSlots = 0;
  for (auto const id : profData.funcProfTransIDs(caller)) {
    auto const record = profData.transRec(id);
    auto const last = record->lastSrcKey();
    if (last.anyFuncEntry() || last.op() != Op::FCallFuncD) continue;
    ASSERT_GT(profData.transCounter(id), 0);
    bool pastMaxStackCells = false;
    auto const& postConditions = record->region()->blocks().back()->postConds();
    // Omitted callee inputs were pushed and cleared in the caller's frame.
    for (auto const& post : postConditions.changed) {
      if (post.location.tag() != LTag::Stack ||
          post.location.stackIdx().offset <= caller->maxStackCells()) {
        continue;
      }
      ASSERT_EQ(TCell, post.type);
      ++omittedSlots;
      pastMaxStackCells = true;
    }
    ASSERT_TRUE(pastMaxStackCells);
    callIds.push_back(id);
  }
  ASSERT_FALSE(callIds.empty());

  ContProfCaptureStats stats;
  std::vector<TransID> capturedIds;
  auto const captured = snapshotContProfProfileRecord(
    profData, *caller, &capturedIds, &stats
  );
  ASSERT_TRUE(captured);
  EXPECT_TRUE(isContProfProfileRecordCompatible(*captured, *caller));
  EXPECT_EQ(omittedSlots, stats.stackPostconditionOmittedSlots);
  EXPECT_EQ(callIds.size(), stats.translationsWithOmittedStackPostconditions);
  EXPECT_EQ(0, stats.rejections[
    static_cast<size_t>(ContProfCaptureRejection::InvalidStackPostconditions)
  ]);
  for (auto const id : callIds) {
    EXPECT_NE(
      capturedIds.end(), std::find(capturedIds.begin(), capturedIds.end(), id)
    );
  }
}

enum class NativeProfileCheck { None, Callers, StackPostconditions };

void runNativeRetranslateAll(
  int numWorkers,
  bool filterEmpty,
  NativeProfileCheck profileCheck = NativeProfileCheck::None
) {
  auto const calls = profileCheck != NativeProfileCheck::None;
  auto const stackPostconditions =
    profileCheck == NativeProfileCheck::StackPostconditions;
  folly::test::TemporaryDirectory directory{"native-retranslate-all"};
  auto const root = directory.path().native() + "/";
  auto const oldSourceRoot = std::exchange(Cfg::Server::SourceRoot, root);
  auto const oldServerMode = std::exchange(Cfg::Server::Mode, false);
  auto const oldRepoAuthoritative =
    std::exchange(Cfg::Repo::Authoritative, true);
  auto const oldJitEnabled = std::exchange(Cfg::Jit::Enabled, true);
  auto const oldPGO = std::exchange(Cfg::Jit::PGO, true);
  auto const oldAsyncProfile =
    std::exchange(Cfg::Eval::EnableAsyncJITProfile, false);
  auto const oldProfileThreshold =
    std::exchange(Cfg::Jit::ProfileThreshold, uint8_t{0});
  auto const oldConcurrently = std::exchange(Cfg::Jit::Concurrently, 1);
  auto const oldProfileBCSize =
    std::exchange(Cfg::Jit::ProfileBCSize, 1 << 20);
  // Keep the call and function-entry snapshots independently capturable.
  auto const oldMaxRegionInstrs = Cfg::Jit::MaxRegionInstrs;
  if (stackPostconditions) Cfg::Jit::MaxRegionInstrs = 1;
  auto const oldPostConditions = Cfg::Jit::PGOUsePostConditions;
  if (stackPostconditions) Cfg::Jit::PGOUsePostConditions = true;
  auto const oldWorkers = std::exchange(Cfg::Jit::WorkerThreads, numWorkers);
  auto const oldRetranslateAllRequest =
    std::exchange(Cfg::Jit::RetranslateAllRequest, 1'000'000u);
  auto const oldRetranslateAllSeconds =
    std::exchange(Cfg::Jit::RetranslateAllSeconds, 1'000'000u);
  auto const oldRerun = std::exchange(Cfg::Jit::RerunRetranslateAll, true);
  auto const oldDebugFunctions = Cfg::Jit::SerdesDebugFunctions;
  Cfg::Jit::SerdesDebugFunctions.clear();
  if (filterEmpty) {
    Cfg::Jit::SerdesDebugFunctions.emplace("native_rta_absent_f253b418");
  }
  auto const oldSerdesMode =
    std::exchange(RuntimeOption::EvalJitSerdesMode, JitSerdesMode::Off);
  SCOPE_EXIT {
    Cfg::Server::SourceRoot = oldSourceRoot;
    Cfg::Server::Mode = oldServerMode;
    Cfg::Repo::Authoritative = oldRepoAuthoritative;
    Cfg::Jit::Enabled = oldJitEnabled;
    Cfg::Jit::PGO = oldPGO;
    Cfg::Eval::EnableAsyncJITProfile = oldAsyncProfile;
    Cfg::Jit::ProfileThreshold = oldProfileThreshold;
    Cfg::Jit::Concurrently = oldConcurrently;
    Cfg::Jit::ProfileBCSize = oldProfileBCSize;
    Cfg::Jit::MaxRegionInstrs = oldMaxRegionInstrs;
    Cfg::Jit::PGOUsePostConditions = oldPostConditions;
    Cfg::Jit::WorkerThreads = oldWorkers;
    Cfg::Jit::RetranslateAllRequest = oldRetranslateAllRequest;
    Cfg::Jit::RetranslateAllSeconds = oldRetranslateAllSeconds;
    Cfg::Jit::RerunRetranslateAll = oldRerun;
    Cfg::Jit::SerdesDebugFunctions = oldDebugFunctions;
    RuntimeOption::EvalJitSerdesMode = oldSerdesMode;
    RID().updateJit();
  };
  RID().updateJit();
  ASSERT_TRUE(RID().getJit());

  std::string hhas;
  for (int i = 0; i < 2; ++i) {
    hhas += ".function N native_rta_f253b418_" + std::to_string(i);
    if (calls && i == 0) {
      // Nontrivial defaults keep the intermediate arity1 entry unvisited.
      hhas += "(N $x = DV0, N $y = DV1) {\nmain:\n  Int 100\n  RetC None\n"
        "DV0:\n  Int 0\n  Int 1\n  Add\n  PopL $x\n"
        "DV1:\n  Int 0\n  Int 1\n  Add\n  PopL $y\n  Enter main\n}\n";
    } else if (calls) {
      hhas += "() {\n  NullUninit\n  NullUninit\n"
        "  FCallFuncD <> 0 1 \"\" \"\" $ - \"\" \"native_rta_f253b418_0\"\n"
        "  PopC\n  NullUninit\n  NullUninit\n"
        "  FCallFuncD <> 0 1 \"\" \"\" $ - \"\" \"native_rta_f253b418_0\"\n"
        "  RetC None\n}\n";
    } else {
      hhas += "() {\n  Int " + std::to_string(100 + i) + "\n  RetC None\n}\n";
    }
  }
  auto const path = root + "functions.php";
  auto const emitter = assemble_string(
    hhas.c_str(), path.c_str(), SHA1{uint64_t{6}}, nullptr,
    RepoOptions::defaults().packageInfo(),
    UnitEmitterAttributes::defaults(), false
  );
  ASSERT_NE(nullptr, emitter);
  ASSERT_FALSE(emitter->m_fatalUnit);
  emitter->m_sn = 0;
  auto const repo = installTestRepo(root + "test.hhbc", {emitter.get()});
  auto const unit = lookupUnit(
    makeStaticString(path), "", nullptr, nullptr, false
  );
  ASSERT_NE(nullptr, unit);
  unit->merge();
  ASSERT_EQ(2, unit->funcs().size());
  if (calls) {
    for (auto const& param : unit->funcs()[0]->params()) {
      ASSERT_FALSE(param.hasTrivialDefaultValue());
    }
  }

  auto const previousProfData = jit::profData();
  auto const createdProfData = globalProfData() == nullptr;
  if (createdProfData) processInitProfData();
  SCOPE_EXIT {
    if (createdProfData) discardProfData();
    *rl_profData = previousProfData;
  };
  requestInitProfData();
  auto const profData = jit::profData();
  ASSERT_NE(nullptr, profData);
  SCOPE_EXIT {
    for (auto const func : unit->funcs()) {
      profData->cleanupFunc(func, {}, {PrologueID{func, 0}});
    }
  };

  auto const invoke = [](Func* func) {
    return Variant::attach(g_context->invokeFuncFew(
      func, nullptr, 0, nullptr, nullptr, RuntimeCoeffects::fixme(), false
    ));
  };
  for (size_t i = 0; i < unit->funcs().size(); ++i) {
    auto const func = unit->funcs()[i];
    auto const result = invoke(func);
    ASSERT_TRUE(result.isInteger());
    EXPECT_EQ(calls ? 100 : 100 + i, result.toInt64());
    if (calls) EXPECT_EQ(100, invoke(func).toInt64());
    ASSERT_TRUE(profData->profiling(func));
    ASSERT_FALSE(profData->optimized(func));
    mcgen::getFuncPrologue(func, 0);
    ASSERT_NE(kInvalidTransID, profData->proflogueTransId(func, 0));
  }

  if (stackPostconditions) {
    checkCapturedCallStackPostconditions(*profData, unit->funcs()[1]);
    return;
  }
  if (profileCheck == NativeProfileCheck::Callers) {
    checkCapturedDirectCallers(*profData, unit->funcs()[0], unit->funcs()[1]);
  }

  ASSERT_FALSE(mcgen::retranslateAllScheduled());
  mcgen::checkRetranslateAll(true, true);
  ASSERT_TRUE(mcgen::retranslateAllComplete());
  EXPECT_TRUE(mcgen::retranslateAllScheduled());
  EXPECT_EQ(0, mcgen::getActiveWorker());
  for (size_t i = 0; i < unit->funcs().size(); ++i) {
    auto const func = unit->funcs()[i];
    auto const start = SrcKey{func, 0, false, SrcKey::FuncEntryTag{}};
    auto const srcRec = tc::findSrcRec(start);
    ASSERT_NE(nullptr, srcRec);
    EXPECT_EQ(!filterEmpty, profData->optimized(func));
    if (filterEmpty) {
      EXPECT_EQ(0, srcRec->numTrans());
      EXPECT_EQ(tc::ustubs().fcallHelperThunk, func->getPrologue(0));
      EXPECT_EQ(
        tc::ustubs().handleTranslateMainFuncEntry, func->getFuncEntry()
      );
    } else {
      EXPECT_NE(0, srcRec->numTrans());
      EXPECT_TRUE(tc::code().inMain(func->getPrologue(0)));
    }
    auto const result = invoke(func);
    ASSERT_TRUE(result.isInteger());
    EXPECT_EQ(calls ? 100 : 100 + i, result.toInt64());
  }
}

struct NativeRetranslateAllTest : testing::TestWithParam<int> {};

TEST_P(NativeRetranslateAllTest, RerunsAndPublishes) {
  auto const numWorkers = GetParam();
  runRepoTest([&] { runNativeRetranslateAll(numWorkers, false); });
}

TEST_P(NativeRetranslateAllTest, FilteredEmptyCohortStillInvalidatesProfiles) {
  auto const numWorkers = GetParam();
  runRepoTest([&] { runNativeRetranslateAll(numWorkers, true); });
}

TEST(ContProfCapture, CapturesDirectCallsAcrossEntryAndPrologueSources) {
  runRepoTest([] {
    runNativeRetranslateAll(1, false, NativeProfileCheck::Callers);
  });
}

TEST(ContProfCapture, CapturesNativeCallsWithTemporaryStackSlots) {
  runRepoTest([] {
    runNativeRetranslateAll(1, false, NativeProfileCheck::StackPostconditions);
  });
}

INSTANTIATE_TEST_SUITE_P(
  WorkerCounts, NativeRetranslateAllTest, testing::Values(1, 4)
);

enum class StartupProfileData {
  Bodies, Prologues, CallGraph, CallsWithoutPrologues, StackState, Variants
};

void optimizeStartupFunctions(int numWorkers,
                              bool discardProfiles = false,
                              bool keepProfiling = false,
                              StartupProfileData data = StartupProfileData::Bodies) {
  auto const eagerPrologues = data == StartupProfileData::Prologues ||
    data == StartupProfileData::CallGraph;
  auto const callGraph = data == StartupProfileData::CallGraph ||
    data == StartupProfileData::CallsWithoutPrologues;
  auto const variants = data == StartupProfileData::Variants;
  auto const numArgs = variants ? 1u : 0u;
  folly::test::TemporaryDirectory directory{"cont-prof-startup-optimize"};
  auto const root = directory.path().native() + "/";
  auto const oldSourceRoot = std::exchange(Cfg::Server::SourceRoot, root);
  auto const oldServerMode = std::exchange(Cfg::Server::Mode, true);
  auto const oldRepoAuthoritative =
    std::exchange(Cfg::Repo::Authoritative, true);
  auto const oldJitEnabled = std::exchange(Cfg::Jit::Enabled, true);
  auto const oldPGO = std::exchange(Cfg::Jit::PGO, true);
  auto const oldAsyncProfile =
    std::exchange(Cfg::Eval::EnableAsyncJITProfile, false);
  auto const oldProfileThreshold =
    std::exchange(Cfg::Jit::ProfileThreshold, uint8_t{0});
  auto const oldInlining = Cfg::HHIR::EnableGenTimeInlining;
  if (callGraph || variants) Cfg::HHIR::EnableGenTimeInlining = false;
  auto const oldConcurrently = std::exchange(Cfg::Jit::Concurrently, 1);
  auto const oldProfileBCSize =
    std::exchange(Cfg::Jit::ProfileBCSize, 1 << 20);
  auto const oldWorkers =
    std::exchange(Cfg::Jit::WorkerThreadsForSerdes, numWorkers);
  auto const oldMaxFunctions =
    std::exchange(Cfg::Jit::ContProfStartupMaxFunctions, 5);
  auto const oldDirectory = std::exchange(
    Cfg::Jit::ContProfCheckpointDirectory, directory.path().native()
  );
  auto const oldCaptureEnabled =
    std::exchange(Cfg::Jit::ContProfCaptureEnabled, true);
  auto const oldRetranslateAllRequest =
    std::exchange(Cfg::Jit::RetranslateAllRequest, 0u);
  auto const oldSerdesMode =
    std::exchange(RuntimeOption::EvalJitSerdesMode, JitSerdesMode::Off);
  auto const oldDisabledByVSDebug =
    std::exchange(Cfg::Jit::DisabledByVSDebug, false);
  SCOPE_EXIT {
    Cfg::Server::SourceRoot = oldSourceRoot;
    Cfg::Server::Mode = oldServerMode;
    Cfg::Repo::Authoritative = oldRepoAuthoritative;
    Cfg::Jit::Enabled = oldJitEnabled;
    Cfg::Jit::PGO = oldPGO;
    Cfg::Eval::EnableAsyncJITProfile = oldAsyncProfile;
    Cfg::Jit::ProfileThreshold = oldProfileThreshold;
    Cfg::HHIR::EnableGenTimeInlining = oldInlining;
    Cfg::Jit::Concurrently = oldConcurrently;
    Cfg::Jit::ProfileBCSize = oldProfileBCSize;
    Cfg::Jit::WorkerThreadsForSerdes = oldWorkers;
    Cfg::Jit::ContProfStartupMaxFunctions = oldMaxFunctions;
    Cfg::Jit::ContProfCheckpointDirectory = oldDirectory;
    Cfg::Jit::ContProfCaptureEnabled = oldCaptureEnabled;
    Cfg::Jit::RetranslateAllRequest = oldRetranslateAllRequest;
    RuntimeOption::EvalJitSerdesMode = oldSerdesMode;
    Cfg::Jit::DisabledByVSDebug = oldDisabledByVSDebug;
    RID().updateJit();
  };
  RID().updateJit();
  ASSERT_TRUE(RID().getJit());

  std::vector<std::string> names;
  std::string hhas;
  for (size_t i = 0; i < 6; ++i) {
    names.push_back("cont_prof_startup_optimize_4fb16b0a_" + std::to_string(i));
    hhas += ".function N " + names.back() +
      (variants ? "(N $value) {\n" : "() {\n");
    if (variants) {
      hhas += "  CGetL $value\n";
    } else if (callGraph && i == 5) {
      hhas += "  NullUninit\n  NullUninit\n"
        "  FCallFuncD <> 0 1 \"\" \"\" $ - \"\" \"" + names[4] + "\"\n";
    } else {
      hhas += "  Int " + std::to_string(100 + i) + "\n";
    }
    hhas += "  RetC None\n}\n";
  }
  if (variants) {
    // HHBC calls enter the full variant chain through the SrcRec's first entry.
    for (auto const& name : names) {
      hhas += ".function N " + name + "_caller(N $value) {\n"
        "  NullUninit\n  NullUninit\n  CGetL $value\n"
        "  FCallFuncD <> 1 1 \"\" \"\" $ - \"\" \"" + name + "\"\n"
        "  RetC None\n}\n";
    }
  }
  auto const emitter = assemble_string(
    hhas.c_str(), (root + "functions.php").c_str(), SHA1{uint64_t{5}},
    nullptr, RepoOptions::defaults().packageInfo(),
    UnitEmitterAttributes::defaults(), false
  );
  ASSERT_NE(nullptr, emitter);
  ASSERT_FALSE(emitter->m_fatalUnit);
  emitter->m_sn = 0;
  auto const repo = installTestRepo(root + "test.hhbc", {emitter.get()});

  std::vector<ContProfProfileRecord> records;
  for (size_t i = 0; i < names.size(); ++i) {
    ContProfProfileRecord record;
    record.header = {{
      "functions.php", std::nullopt, emitter->bcSha1(), names[i],
      std::nullopt, std::nullopt
    }, 1};
    record.translations = {{ContProfStartKind::FuncEntry, 0, 3, 10 * (i + 1)}};
    record.translations.front().asmSize = 32;
    record.ordering = {33, static_cast<uint32_t>(10 * (i + 1))};
    if (variants) {
      record.translations.front().offsetOrNumEntryArgs = numArgs;
      record.translations.front().localTypeGuards = {{0, Type::kInt}};
      record.translations.push_back(record.translations.front());
      record.translations.back().localTypeGuards = {{0, Type::kStr}};
      record.ordering = {65, static_cast<uint32_t>(20 * (i + 1))};
    }
    if (data == StartupProfileData::StackState) {
      auto const& fe = emitter->fevec()[i];
      auto const retOffset = instrLen(fe->bc());
      ASSERT_LT(retOffset, fe->bcPos());
      ASSERT_EQ(Op::RetC, peek_op(fe->bc() + retOffset));
      record.translations.front().regionLength = 2;
      record.translations.front().stackPostConditions = {{1, true, Type::kInt}};
      record.translations.push_back({
        ContProfStartKind::Bytecode, static_cast<uint32_t>(retOffset),
        1, 10 * (i + 1), {}, {0},
      });
      record.translations.back().initialSpOffset = 1;
      record.translations.back().stackTypeGuards = {{1, Type::kInt}};
    }
    if (callGraph && i == 5) record.translations.front().regionLength = 5;
    if (eagerPrologues) record.prologues = {{0, 10 * (i + 1), 32}};
    records.push_back(std::move(record));
  }
  if (callGraph) {
    auto stale = records[5].header.funcKey;
    stale.bytecodeUnitHash = SHA1{uint64_t{99}};
    auto missing = records[5].header.funcKey;
    missing.resolutionUnitPath = "missing.php";
    records[4].callers = {
      {records[5].header.funcKey, 100},
      {records[0].header.funcKey, 100'000}, // below the import cap
      {stale, 100'000},
      {missing, 100'000},
    };
    std::sort(records[4].callers.begin(), records[4].callers.end(),
      [](auto const& a, auto const& b) { return a.funcKey < b.funcKey; });
  }
  ASSERT_TRUE(writeContProfCheckpointFile(
    root + "jit.cprof", records, {"functions.php"}
  ));

  auto const previousProfData = jit::profData();
  auto const createdProfData = globalProfData() == nullptr;
  if (createdProfData) processInitProfData();
  SCOPE_EXIT {
    if (createdProfData) discardProfData();
    *rl_profData = previousProfData;
  };
  requestInitProfData();
  auto const profData = jit::profData();
  ASSERT_NE(nullptr, profData);
  std::vector<Func*> funcs;
  SCOPE_EXIT {
    for (auto const func : funcs) {
      profData->cleanupFunc(func, {}, {PrologueID{func, numArgs}});
    }
  };

  Func* profilingFunc = nullptr;
  SrcKey profilingStart;
  TCA profilingEntry = nullptr;
  TCA profilingPrologue = nullptr;
  if (keepProfiling) {
    auto const prepared = prepareContProfStartupCandidates(
      {records.front()}, 1, {"functions.php"}
    );
    ASSERT_EQ(1, prepared.candidates.size());
    profilingFunc = prepared.candidates.front().func;
    profilingStart = prepared.candidates.front().translations.front().start;
    auto const result = Variant::attach(g_context->invokeFuncFew(
      profilingFunc, nullptr, 0, nullptr, nullptr,
      RuntimeCoeffects::fixme(), false
    ));
    ASSERT_TRUE(result.isInteger());
    ASSERT_TRUE(profData->profiling(profilingFunc));
    ASSERT_FALSE(profData->optimized(profilingFunc));
    auto const srcRec = tc::findSrcRec(profilingStart);
    ASSERT_NE(nullptr, srcRec);
    ASSERT_NE(0, srcRec->numTrans());
    profilingEntry = srcRec->getTopTranslation();
    profilingPrologue = profilingFunc->getPrologue(0);
  }

  auto const counter = [](const char* name) {
    return ServiceData::exportCounterByKey(name).value_or(0);
  };
  auto const errors = counter("jit.cprof.startup.errors");
  auto const captures = counter("jit.cprof.capture.opportunities");
  auto const attempts = counter("jit.cprof.startup.optimize_attempts");
  ASSERT_TRUE(contProfStartupActive());
  consumeContProfAtStartup();
  for (auto const key : {
    "jit.cprof_startup.time",
    "jit.cprof_read.time",
    "jit.cprof_resolve.time",
    "jit.cprof_load_units.time",
    "jit.cprof_merge_units.time",
    "jit.cprof_prepare.time",
    "jit.cprof_install.time",
    "jit.cprof_optimize.time",
  }) {
    EXPECT_TRUE(ServiceData::exportCounterByKey(key).has_value()) << key;
  }
  auto const published = 5;
  EXPECT_EQ(errors, counter("jit.cprof.startup.errors"));
  EXPECT_EQ(captures, counter("jit.cprof.capture.opportunities"));
  EXPECT_EQ(attempts + published, counter("jit.cprof.startup.optimize_attempts"));
  EXPECT_EQ(published, counter("jit.cprof.startup.published_funcs"));
  ASSERT_EQ(discardProfiles ? nullptr : profData, globalProfData());
  ASSERT_EQ(profData, jit::profData());
  if (callGraph) EXPECT_EQ(50, profData->baseProfCount());

  if (keepProfiling) {
    EXPECT_FALSE(mcgen::retranslateAllScheduled());
    EXPECT_FALSE(profData->optimized(profilingFunc));
    EXPECT_EQ(profilingEntry,
              tc::findSrcRec(profilingStart)->getTopTranslation());
    EXPECT_EQ(profilingPrologue, profilingFunc->getPrologue(0));
    EXPECT_TRUE(mcgen::retranslateOpt(profilingFunc));
    EXPECT_TRUE(profData->optimized(profilingFunc));
    EXPECT_EQ(captures + 1, counter("jit.cprof.capture.opportunities"));
  }

  ASSERT_TRUE(RID().getJit());
  ASSERT_TRUE(rds::local::tcCheck());
  for (size_t i = 0; i < names.size(); ++i) {
    auto const func = Func::lookup(makeStaticString(names[i]));
    ASSERT_NE(nullptr, func);
    funcs.push_back(func);
    auto const optimized = i >= names.size() - published || keepProfiling;
    EXPECT_EQ(optimized, profData->optimized(func));
    if (i == 0) {
      EXPECT_EQ(!keepProfiling, profData->funcProfTransIDs(func).empty());
      continue;
    }
    auto const start = contProfTranslationSrcKey(
      records[i].translations[0], *func
    );
    ASSERT_TRUE(start);
    auto const srcRec = tc::findSrcRec(*start);
    ASSERT_NE(nullptr, srcRec);
    if (!optimized) {
      EXPECT_FALSE(profData->funcProfTransIDs(func).empty());
      EXPECT_EQ(0, srcRec->numTrans());
      continue;
    }
    ASSERT_NE(0, srcRec->numTrans());
    if (variants) {
      auto const ids = profData->funcProfTransIDs(func);
      ASSERT_EQ(2, ids.size());
      std::vector<Type> guardTypes;
      for (auto const id : ids) {
        auto const record = profData->transRec(id);
        EXPECT_EQ(*start, record->srcKey());
        auto const& guards = record->region()->entry()->typePreConditions();
        ASSERT_EQ(1, guards.size());
        EXPECT_EQ(Location{Location::Local{0}}, guards.front().location);
        guardTypes.push_back(guards.front().type);
        EXPECT_EQ(10 * (i + 1), profData->transCounter(id));
      }
      EXPECT_EQ((std::vector<Type>{TInt, TStr}), guardTypes);

      auto const caller = Func::lookup(makeStaticString(names[i] + "_caller"));
      ASSERT_NE(nullptr, caller);
      funcs.push_back(caller);
      auto const numTrans = srcRec->numTrans();
      auto const intArg = make_tv<KindOfInt64>(100 + i);
      auto const intResult = Variant::attach(g_context->invokeFuncFew(
        caller, nullptr, numArgs, nullptr, &intArg,
        RuntimeCoeffects::fixme(), false
      ));
      ASSERT_TRUE(intResult.isInteger());
      EXPECT_EQ(100 + i, intResult.toInt64());

      auto const strArg = make_tv<KindOfString>(
        makeStaticString(names[i])
      );
      auto const strResult = Variant::attach(g_context->invokeFuncFew(
        caller, nullptr, numArgs, nullptr, &strArg,
        RuntimeCoeffects::fixme(), false
      ));
      ASSERT_TRUE(strResult.isString());
      EXPECT_EQ(names[i], strResult.toString().toCppString());
      EXPECT_EQ(numTrans, srcRec->numTrans());
      continue;
    }
    auto const prologue = func->getPrologue(numArgs);
    if (eagerPrologues) EXPECT_TRUE(tc::code().inMain(prologue));
    auto const result = Variant::attach(g_context->invokeFuncFew(
      func, nullptr, 0, nullptr, nullptr, RuntimeCoeffects::fixme(), false
    ));
    ASSERT_TRUE(result.isInteger());
    EXPECT_EQ(callGraph && i == 5 ? 104 : 100 + i, result.toInt64());
    if (eagerPrologues) EXPECT_EQ(prologue, func->getPrologue(0));
  }
}

struct ContProfStartupOptimizeTest : testing::TestWithParam<int> {};

TEST_P(ContProfStartupOptimizeTest, PublishesSelectedFunctionsWithoutRecapturing) {
  auto const numWorkers = GetParam();
  runRepoTest([&] { optimizeStartupFunctions(numWorkers); });
}

INSTANTIATE_TEST_SUITE_P(
  WorkerCounts, ContProfStartupOptimizeTest, testing::Values(1, 4)
);

TEST_P(ContProfStartupOptimizeTest, PreservesUnrelatedProfiling) {
  auto const numWorkers = GetParam();
  runRepoTest([&] { optimizeStartupFunctions(numWorkers, false, true); });
}

TEST_P(ContProfStartupOptimizeTest, PublishesObservedProloguesBeforeCalls) {
  auto const numWorkers = GetParam();
  runRepoTest([&] {
    optimizeStartupFunctions(numWorkers, false, false, StartupProfileData::Prologues);
  });
}

TEST_P(ContProfStartupOptimizeTest, PublishesCallsUsingOnlyAcceptedGraphEndpoints) {
  auto const numWorkers = GetParam();
  runRepoTest([&] {
    optimizeStartupFunctions(numWorkers, false, false, StartupProfileData::CallGraph);
  });
}

TEST_P(ContProfStartupOptimizeTest, ExecutesCallsWithoutObservedPrologues) {
  auto const numWorkers = GetParam();
  runRepoTest([&] {
    optimizeStartupFunctions(
      numWorkers, false, false, StartupProfileData::CallsWithoutPrologues
    );
  });
}

TEST_P(ContProfStartupOptimizeTest, ExecutesNonzeroStackContinuations) {
  auto const numWorkers = GetParam();
  runRepoTest([&] {
    optimizeStartupFunctions(
      numWorkers, false, false, StartupProfileData::StackState
    );
  });
}

TEST_P(ContProfStartupOptimizeTest, ExecutesBothImportedTypeVariants) {
  auto const numWorkers = GetParam();
  runRepoTest([&] {
    optimizeStartupFunctions(
      numWorkers, false, false, StartupProfileData::Variants
    );
  });
}

TEST(ContProfConsume, FinishesPublishingAtProfileLimit) {
  runRepoTest([] {
    auto const oldMaxLiveMainUsage =
      std::exchange(Cfg::Jit::MaxLiveMainUsage, 0);
    auto const oldReusableTC =
      std::exchange(Cfg::Eval::EnableReusableTC, false);
    auto const oldKeepProfData = std::exchange(Cfg::Eval::KeepProfData, false);
    SCOPE_EXIT {
      Cfg::Jit::MaxLiveMainUsage = oldMaxLiveMainUsage;
      Cfg::Eval::EnableReusableTC = oldReusableTC;
      Cfg::Eval::KeepProfData = oldKeepProfData;
    };
    // Translation debugging retains ProfData; otherwise publication detaches it.
    optimizeStartupFunctions(1, !transdb::enabled());
  });
}

TEST_F(ContProfConsumeTest, PreparesCallTargetWithoutCalleeRecord) {
  auto calleeUnit = makeCalleeUnit();
  ASSERT_NE(nullptr, calleeUnit);
  ASSERT_EQ(1, calleeUnit->funcs().size());
  calleeUnit->merge();
  auto const callee = calleeUnit->funcs()[0];
  auto const calleeKey = makeContProfFuncKey(*callee);
  ASSERT_TRUE(calleeKey);
  ASSERT_NE(m_alpha.header.funcKey.resolutionUnitPath,
            calleeKey->resolutionUnitPath);
  m_units.emplace(calleeKey->resolutionUnitPath, calleeUnit.get());

  CallTargetProfile value{};
  value.report(callee);
  auto const snapshot = snapshotTestTargetProfile(value, callTargetProfileKey());
  ASSERT_TRUE(snapshot);
  std::vector<std::string> const expectedPaths{calleeKey->resolutionUnitPath};
  EXPECT_EQ(expectedPaths, contProfTargetProfileUnitPaths(*snapshot));
  m_alpha.translations.front().targetProfiles = {*snapshot};

  auto const prepared = prepareContProfStartupCandidates({m_alpha}, m_units, 1);
  ASSERT_EQ(1, prepared.candidates.size());
  auto const& candidate = prepared.candidates.front();
  EXPECT_EQ(m_alphaFunc, candidate.func);
  ASSERT_EQ(1, candidate.translations.size());
  auto const& translation = candidate.translations.front();
  EXPECT_EQ(7, translation.executionCount);
  ASSERT_EQ(1, translation.targetProfiles.size());
  auto const& target = translation.targetProfiles.front().callTarget;
  ASSERT_TRUE(target);
  auto const choices = target->choose();
  ASSERT_EQ(1, choices.size());
  EXPECT_EQ(callee, choices.front().func);
  EXPECT_DOUBLE_EQ(1.0, choices.front().probability);
}

TEST_F(ContProfConsumeTest, UnavailableCallTargetPreservesCallerAndOtherSites) {
  auto calleeUnit = makeCalleeUnit();
  ASSERT_NE(nullptr, calleeUnit);
  ASSERT_EQ(1, calleeUnit->funcs().size());
  calleeUnit->merge();
  CallTargetProfile value{};
  value.report(calleeUnit->funcs()[0]);
  auto const callTarget = snapshotTestTargetProfile(value, callTargetProfileKey());
  ASSERT_TRUE(callTarget);
  DecRefProfile const decRef{7, 5, 2, 3, 0, KindOfString};
  auto const otherSite = snapshotTestTargetProfile(decRef, decRefProfileKey(0));
  ASSERT_TRUE(otherSite);
  m_alpha.translations.front().targetProfiles = {*otherSite, *callTarget};

  // The callee unit is intentionally absent from the available-unit map.
  auto const prepared = prepareContProfStartupCandidates({m_alpha}, m_units, 1);
  ASSERT_EQ(1, prepared.candidates.size());
  auto const& candidate = prepared.candidates.front();
  EXPECT_EQ(m_alphaFunc, candidate.func);
  ASSERT_EQ(1, candidate.translations.size());
  auto const& translation = candidate.translations.front();
  EXPECT_EQ(SrcKey(m_alphaFunc, 1, false, SrcKey::FuncEntryTag{}),
            translation.start);
  EXPECT_EQ(7, translation.executionCount);
  ASSERT_NE(nullptr, translation.region);
  EXPECT_EQ(2, translation.region->entry()->length());
  ASSERT_EQ(1, translation.targetProfiles.size());
  EXPECT_EQ(ContProfTargetProfileKind::DecRef,
            translation.targetProfiles.front().kind);
  EXPECT_EQ(otherSite->payload, translation.targetProfiles.front().payload);
}

TEST_F(ContProfConsumeTest, DropsConflictingMethSitesAndKeepsAgreement) {
  auto const popOffset = instrLen(m_alphaFunc->at(0));
  auto const midOffset = popOffset + instrLen(m_alphaFunc->at(popOffset));
  // Cover the synthetic entry, Null, PopC, and the Null at the shared site.
  m_alpha.translations.front().regionLength = 4;
  auto calleeUnit = makeCalleeUnit();
  ASSERT_NE(nullptr, calleeUnit);
  calleeUnit->merge();
  auto const base =
    Class::lookup(makeStaticString("ContProfConsumeMethBase_c2a07e49"));
  auto const child =
    Class::lookup(makeStaticString("ContProfConsumeMethChild_c2a07e49"));
  ASSERT_NE(nullptr, base);
  ASSERT_NE(nullptr, child);
  auto const method = base->lookupMethod(makeStaticString("f"));
  auto const otherMethod = child->lookupMethod(makeStaticString("f"));
  ASSERT_NE(nullptr, method);
  ASSERT_NE(nullptr, otherMethod);
  ASSERT_NE(method, otherMethod);
  auto const key = makeContProfFuncKey(*method);
  ASSERT_TRUE(key);
  m_units.emplace(key->resolutionUnitPath, calleeUnit.get());

  MethProfile first;
  first.reportMeth(base, method, nullptr);
  MethProfile second;
  second.reportMeth(child, otherMethod, nullptr);
  auto const name = makeStaticString("MethProfile-FCallObjMethod");
  auto const firstSite = snapshotTestTargetProfile(first, name, midOffset);
  auto const secondSite = snapshotTestTargetProfile(second, name, midOffset);
  auto const otherName = makeStaticString("MethProfile-Other");
  auto const otherMethSite = snapshotTestTargetProfile(first, otherName, midOffset);
  DecRefProfile const decRef{7, 5, 2, 3, 0, KindOfString};
  auto const decRefSite =
    snapshotTestTargetProfile(decRef, decRefProfileKey(0), midOffset);
  ASSERT_TRUE(firstSite);
  ASSERT_TRUE(secondSite);
  ASSERT_TRUE(otherMethSite);
  ASSERT_TRUE(decRefSite);

  for (auto const conflict : {false, true}) {
    SCOPED_TRACE(conflict);
    auto record = m_alpha;
    record.translations.front().targetProfiles = {
      *decRefSite, *firstSite, *otherMethSite
    };
    ContProfProfileTranslation bytecode{
      ContProfStartKind::Bytecode, static_cast<uint32_t>(midOffset), 2, 11
    };
    bytecode.targetProfiles = {*decRefSite, conflict ? *secondSite : *firstSite};
    record.translations.push_back(std::move(bytecode));

    auto const prepared = prepareContProfStartupCandidates({record}, m_units, 1);
    ASSERT_EQ(1, prepared.candidates.size());
    auto const& translations = prepared.candidates.front().translations;
    ASSERT_EQ(2, translations.size());
    EXPECT_EQ(7, translations[0].executionCount);
    EXPECT_EQ(11, translations[1].executionCount);
    ASSERT_EQ(conflict ? 2 : 3, translations[0].targetProfiles.size());
    ASSERT_EQ(conflict ? 1 : 2, translations[1].targetProfiles.size());
    for (auto const& translation : translations) {
      EXPECT_EQ(decRefSite->payload, translation.targetProfiles.front().payload);
    }
    auto const& retainedOther = translations[0].targetProfiles.back();
    EXPECT_EQ(otherName, retainedOther.name);
    ASSERT_NE(nullptr, retainedOther.meth);
    EXPECT_EQ(method, retainedOther.meth->uniqueMeth());
    if (!conflict) {
      MethProfile aggregate;
      for (auto const& translation : translations) {
        auto const& target = translation.targetProfiles[1].meth;
        ASSERT_NE(nullptr, target);
        MethProfile::reduce(aggregate, *target);
      }
      EXPECT_EQ(method, aggregate.uniqueMeth());
      EXPECT_EQ(nullptr, aggregate.baseMeth());
      EXPECT_EQ(nullptr, aggregate.interfaceMeth());
    }
  }

  // Different entry arities share offset -2 but have independent profile keys.
  auto entries = m_alpha;
  entries.translations = {
    {ContProfStartKind::FuncEntry, 0, 1, 7},
    {ContProfStartKind::FuncEntry, 1, 1, 11},
  };
  for (size_t i = 0; i < entries.translations.size(); ++i) {
    auto site = i == 0 ? *firstSite : *secondSite;
    site.bytecodeOffset = kTargetProfileFuncEntryOffset;
    entries.translations[i].targetProfiles = {std::move(site)};
  }
  auto const entryCandidates = prepareContProfStartupCandidates(
    {entries}, m_units, 1
  );
  ASSERT_EQ(1, entryCandidates.candidates.size());
  auto const& entryTranslations = entryCandidates.candidates[0].translations;
  ASSERT_EQ(2, entryTranslations.size());
  for (size_t i = 0; i < entryTranslations.size(); ++i) {
    ASSERT_EQ(1, entryTranslations[i].targetProfiles.size());
    auto const& target = entryTranslations[i].targetProfiles[0].meth;
    ASSERT_NE(nullptr, target);
    EXPECT_EQ(i == 0 ? method : otherMethod, target->uniqueMeth());
  }

  // Variants of the same entry can reduce together; conflicting methods cannot.
  entries.translations[0].offsetOrNumEntryArgs = 1;
  for (auto const conflict : {false, true}) {
    SCOPED_TRACE(conflict);
    auto record = entries;
    if (!conflict) {
      record.translations[1].targetProfiles =
        record.translations[0].targetProfiles;
    }
    auto const variants = prepareContProfStartupCandidates({record}, m_units, 1);
    ASSERT_EQ(1, variants.candidates.size());
    ASSERT_EQ(2, variants.candidates[0].translations.size());
    for (auto const& translation : variants.candidates[0].translations) {
      ASSERT_EQ(conflict ? 0 : 1, translation.targetProfiles.size());
      if (!conflict) {
        ASSERT_NE(nullptr, translation.targetProfiles[0].meth);
        EXPECT_EQ(method, translation.targetProfiles[0].meth->uniqueMeth());
      }
    }
  }

  auto const asyncFunc = m_unit->funcs()[2];
  auto offset = instrLen(asyncFunc->at(0));
  ASSERT_EQ(Op::Await, peek_op(asyncFunc->at(offset)));
  offset += instrLen(asyncFunc->at(offset));
  auto const asyncKey = makeContProfFuncKey(*asyncFunc);
  ASSERT_TRUE(asyncKey);
  ContProfProfileRecord asyncRecord;
  asyncRecord.header = {*asyncKey, 1};
  asyncRecord.translations = {
    {ContProfStartKind::FuncEntry, 1, 3, 500},
    {ContProfStartKind::Bytecode, static_cast<uint32_t>(offset), 3, 7},
    {ContProfStartKind::AsyncBytecode, static_cast<uint32_t>(offset), 3, 11},
  };
  for (size_t i = 1; i < asyncRecord.translations.size(); ++i) {
    auto site = i == 1 ? *firstSite : *secondSite;
    site.bytecodeOffset = offset;
    asyncRecord.translations[i].initialSpOffset = 1;
    asyncRecord.translations[i].targetProfiles = {std::move(site)};
  }
  auto const asyncCandidates = prepareContProfStartupCandidates(
    {asyncRecord}, m_units, 1
  );
  ASSERT_EQ(1, asyncCandidates.candidates.size());
  auto const& asyncTranslations = asyncCandidates.candidates[0].translations;
  ASSERT_EQ(3, asyncTranslations.size());
  EXPECT_EQ(ResumeMode::None, asyncTranslations[1].start.resumeMode());
  EXPECT_EQ(ResumeMode::Async, asyncTranslations[2].start.resumeMode());
  for (size_t i = 1; i < asyncTranslations.size(); ++i) {
    ASSERT_EQ(1, asyncTranslations[i].targetProfiles.size());
    auto const& target = asyncTranslations[i].targetProfiles[0].meth;
    ASSERT_NE(nullptr, target);
    EXPECT_EQ(i == 1 ? method : otherMethod, target->uniqueMeth());
  }

  auto unavailable = m_units;
  unavailable.erase(key->resolutionUnitPath);
  m_alpha.translations.front().targetProfiles = {*decRefSite, *firstSite};
  auto const prepared = prepareContProfStartupCandidates({m_alpha}, unavailable, 1);
  ASSERT_EQ(1, prepared.candidates.size());
  auto const& translations = prepared.candidates.front().translations;
  ASSERT_EQ(1, translations.size());
  EXPECT_EQ(7, translations.front().executionCount);
  ASSERT_EQ(1, translations.front().targetProfiles.size());
  EXPECT_EQ(decRefSite->payload, translations.front().targetProfiles.front().payload);
}

TEST_F(ContProfConsumeTest, RestoresAPCKeysWhenNoFunctionRecordResolves) {
  auto const apc = ExtensionRegistry::get("apc");
  ASSERT_NE(nullptr, apc);
  auto const oldWarmupData = apc->getWarmupData();
  apc->setWarmupData(nullptr);
  SCOPE_EXIT {
    if (auto const data = apc->getWarmupData()) DecRefSharedArray(data);
    apc->setWarmupData(oldWarmupData);
  };

  BlobEncoder encoder;
  encoder.lazyCount([&] {
    encoder(std::string_view{"cfgr:cont-prof-prepare:sv"});
    return uint32_t{1};
  });
  ExtensionRegistry::SerializedExtensions const extensions{
    {"apc", encoder.take()}
  };
  auto record = m_alpha;
  record.header.funcKey.resolutionUnitPath += ".missing";
  auto const prepared = prepareContProfStartupCandidates(
    {record}, 1, {}, extensions
  );
  EXPECT_TRUE(prepared.candidates.empty());
  auto const data = apc->getWarmupData();
  ASSERT_NE(nullptr, data);
  ASSERT_EQ(1, data->size());
  auto const key = data->get(int64_t{0});
  ASSERT_TRUE(isStringType(key.m_type));
  EXPECT_EQ("cfgr:cont-prof-prepare:sv", key.m_data.pstr->toCppString());
}

TEST(ContProfConsume, StartupActivation) {
  auto const oldServerMode = std::exchange(Cfg::Server::Mode, true);
  auto const oldRepoAuthoritative =
    std::exchange(Cfg::Repo::Authoritative, true);
  auto const oldMaxFunctions =
    std::exchange(Cfg::Jit::ContProfStartupMaxFunctions, 1);
  auto const oldDirectory = std::exchange(
    Cfg::Jit::ContProfCheckpointDirectory,
    std::string{"/tmp/cont-prof-startup-activation"}
  );
  auto const oldJitEnabled = std::exchange(Cfg::Jit::Enabled, true);
  auto const oldPGO = std::exchange(Cfg::Jit::PGO, true);
  auto const oldRetranslateAllRequest =
    std::exchange(Cfg::Jit::RetranslateAllRequest, 0u);
  auto const oldRetranslateAllSeconds =
    std::exchange(Cfg::Jit::RetranslateAllSeconds, 1u);
  auto const oldSerdesMode =
    std::exchange(RuntimeOption::EvalJitSerdesMode, JitSerdesMode::Off);
  auto const oldDisabledByVSDebug =
    std::exchange(Cfg::Jit::DisabledByVSDebug, false);
  SCOPE_EXIT {
    Cfg::Server::Mode = oldServerMode;
    Cfg::Repo::Authoritative = oldRepoAuthoritative;
    Cfg::Jit::ContProfStartupMaxFunctions = oldMaxFunctions;
    Cfg::Jit::ContProfCheckpointDirectory = oldDirectory;
    Cfg::Jit::Enabled = oldJitEnabled;
    Cfg::Jit::PGO = oldPGO;
    Cfg::Jit::RetranslateAllRequest = oldRetranslateAllRequest;
    Cfg::Jit::RetranslateAllSeconds = oldRetranslateAllSeconds;
    RuntimeOption::EvalJitSerdesMode = oldSerdesMode;
    Cfg::Jit::DisabledByVSDebug = oldDisabledByVSDebug;
  };

  EXPECT_TRUE(contProfStartupActive());

  Cfg::Server::Mode = false;
  EXPECT_FALSE(contProfStartupActive());
  Cfg::Server::Mode = true;

  Cfg::Repo::Authoritative = false;
  EXPECT_FALSE(contProfStartupActive());
  Cfg::Repo::Authoritative = true;

  Cfg::Jit::ContProfStartupMaxFunctions = 0;
  EXPECT_FALSE(contProfStartupActive());
  Cfg::Jit::ContProfStartupMaxFunctions = 1;

  Cfg::Jit::ContProfCheckpointDirectory.clear();
  EXPECT_FALSE(contProfStartupActive());
  Cfg::Jit::ContProfCheckpointDirectory = "/tmp/cont-prof-startup-activation";

  Cfg::Jit::Enabled = false;
  EXPECT_FALSE(contProfStartupActive());
  Cfg::Jit::Enabled = true;

  Cfg::Jit::PGO = false;
  EXPECT_FALSE(contProfStartupActive());
  Cfg::Jit::PGO = true;

  Cfg::Jit::RetranslateAllRequest = 1;
  EXPECT_FALSE(contProfStartupActive());
  Cfg::Jit::RetranslateAllRequest = 0;

  RuntimeOption::EvalJitSerdesMode = JitSerdesMode::Deserialize;
  EXPECT_FALSE(contProfStartupActive());
  RuntimeOption::EvalJitSerdesMode = JitSerdesMode::Off;

  EXPECT_TRUE(contProfStartupActive());
}

}
}
