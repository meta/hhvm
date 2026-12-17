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

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <thread>
#include <utility>

#include <folly/ScopeGuard.h>
#include <gtest/gtest.h>

#include "hphp/runtime/base/program-functions.h"
#include "hphp/runtime/base/static-string-table.h"
#include "hphp/runtime/vm/func-emitter.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/jit/prof-data.h"
#include "hphp/runtime/vm/jit/region-selection.h"
#include "hphp/runtime/vm/jit/srcdb.h"
#include "hphp/runtime/vm/jit/tc-internal.h"
#include "hphp/runtime/vm/jit/tc.h"
#include "hphp/runtime/vm/jit/write-lease.h"
#include "hphp/runtime/vm/unit-emitter.h"
#include "hphp/runtime/vm/unit.h"
#include "hphp/util/configs/eval.h"
#include "hphp/util/configs/jit.h"

#include "hphp/runtime/vm/jit/mcgen-async.h"

namespace HPHP::jit {
namespace {

void checkAsyncOptimizationLease() {
  auto const oldPGO = std::exchange(Cfg::Jit::PGO, true);
  auto const oldConcurrently = std::exchange(Cfg::Jit::Concurrently, 1);
  auto const oldViews =
    std::exchange(Cfg::Jit::EnableConcurrentCodeViews, false);
  auto const oldReusableTC = std::exchange(Cfg::Eval::EnableReusableTC, false);
  auto const oldWorkers = std::exchange(Cfg::Eval::AsyncJitWorkerThreads, 1);
  auto const oldRTARequest = std::exchange(Cfg::Jit::RetranslateAllRequest, 0);
  auto const oldRTASeconds = std::exchange(Cfg::Jit::RetranslateAllSeconds, 0);
  SCOPE_EXIT {
    Cfg::Jit::PGO = oldPGO;
    Cfg::Jit::Concurrently = oldConcurrently;
    Cfg::Jit::EnableConcurrentCodeViews = oldViews;
    Cfg::Eval::EnableReusableTC = oldReusableTC;
    Cfg::Eval::AsyncJitWorkerThreads = oldWorkers;
    Cfg::Jit::RetranslateAllRequest = oldRTARequest;
    Cfg::Jit::RetranslateAllSeconds = oldRTASeconds;
  };

  UnitEmitter ue{
    SHA1{305}, SHA1{306}, RepoOptions::defaults().packageInfo()
  };
  ue.m_filepath = makeStaticString("mcgen-async.php");
  auto const fe = ue.newFuncEmitter(makeStaticString("async_optimize_lease"));
  fe->init(1, 1, AttrNone, nullptr, false);
  fe->retTypeConstraints = TypeIntersectionConstraint{TypeConstraint{}};
  fe->recordSourceLocation(HPHP::Location::Range{1, 1, 1, 1}, 0);
  fe->emitOp(Op::Null);
  fe->emitOp(Op::RetC);
  fe->emitByte(static_cast<uint8_t>(VerifyRetKind::None));
  fe->maxStackCells = 1;
  fe->finish();
  ue.finish();
  auto const unit = ue.create().release();
  SCOPE_EXIT { unit->startDestroy(); };
  ASSERT_EQ(1, unit->funcs().size());
  auto const func = unit->funcs().front();
  auto const sk = SrcKey{func, 0, false, SrcKey::FuncEntryTag{}};
  auto const srcRec = tc::createSrcRec(sk, SBInvOffset{0});
  ASSERT_NE(nullptr, srcRec);

  auto const previousProfData = profData();
  auto const createdProfData = globalProfData() == nullptr;
  if (createdProfData) processInitProfData();
  SCOPE_EXIT {
    if (createdProfData) discardProfData();
    *rl_profData = previousProfData;
  };
  requestInitProfData();
  auto const pd = profData();
  ASSERT_NE(nullptr, pd);
  SCOPE_EXIT { pd->cleanupFunc(func, {sk}, {}); };
  auto const region = std::make_shared<RegionDesc>();
  region->addBlock(sk, 3, SBInvOffset{0});
  auto const id = pd->allocTransID();
  pd->addTransProfile(id, region, {}, 0);
  *pd->transCounterAddr(id) = pd->counterDefault() - 10;
  pd->setProfiling(func);

  // Worker sessions are NonVM; permission to take the foreground lease here
  // does not enable lease acquisition on the async worker thread.
  setMayAcquireLease(true);
  SCOPE_EXIT { setMayAcquireLease(false); };
  {
    LeaseHolder foreground{func, TransKind::Profile};
    ASSERT_TRUE(foreground);
    mcgen::enqueueAsyncTranslateOptRequest(func);
    mcgen::waitForAsyncTranslationWorkerThreadsToEmpty();
    ASSERT_FALSE(pd->optimized(func));
    EXPECT_FALSE(func->atomicFlags().check(Func::Flags::LockedForAsyncJit));
    EXPECT_EQ(0, srcRec->numTrans());
  }

  // A contended job must remain eligible, and its NonVM worker must be able
  // to acquire the lease and publish when the foreground owner releases it.
  mcgen::enqueueAsyncTranslateOptRequest(func);
  mcgen::waitForAsyncTranslationWorkerThreadsToEmpty();
  EXPECT_TRUE(pd->optimized(func));
  EXPECT_FALSE(func->atomicFlags().check(Func::Flags::LockedForAsyncJit));
  EXPECT_FALSE(func->atomicFlags().check(Func::Flags::Locked));
  EXPECT_GT(srcRec->numTrans(), 0);
  EXPECT_NE(nullptr, srcRec->getTopTranslation());
}

TEST(MCGenAsync, OptimizationRetriesAfterFunctionLeaseContention) {
  // Isolate the process-global dispatcher and its worker-count configuration.
  auto const oldDeathTestStyle = GTEST_FLAG_GET(death_test_style);
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  SCOPE_EXIT { GTEST_FLAG_SET(death_test_style, oldDeathTestStyle); };
  ASSERT_EXIT({
    std::thread{[] {
      HphpSessionAndThread session{Treadmill::SessionKind::UnitTests};
      checkAsyncOptimizationLease();
    }}.join();
    auto const result = testing::UnitTest::GetInstance()
      ->current_test_info()->result();
    for (int i = 0; i < result->total_part_count(); ++i) {
      auto const& part = result->GetTestPartResult(i);
      if (!part.failed()) continue;
      std::fprintf(stderr, "%s:%d\n%s\n",
                   part.file_name() ? part.file_name() : "unknown",
                   part.line_number(), part.message());
    }
    std::fflush(stderr);
    std::_Exit(testing::Test::HasFailure() ? 1 : 0);
  }, testing::ExitedWithCode(0), "");
}

void checkAsyncRegionAtTCLimit() {
  Cfg::Jit::PGO = true;
  Cfg::Jit::Concurrently = 1;
  Cfg::Jit::EnableConcurrentCodeViews = false;
  Cfg::Jit::ProfileThreshold = 0;
  Cfg::Jit::MaxTranslations = 1;
  Cfg::Jit::MaxProfileTranslations = 4;
  Cfg::Jit::RetranslateAllRequest = 0;
  Cfg::Jit::RetranslateAllSeconds = 0;
  Cfg::Eval::EnableReusableTC = false;
  Cfg::Eval::EnableAsyncJIT = true;
  Cfg::Eval::AsyncJitWorkerThreads = 1;

  UnitEmitter ue{
    SHA1{307}, SHA1{308}, RepoOptions::defaults().packageInfo()
  };
  ue.m_filepath = makeStaticString("mcgen-async-tc-limit.php");
  auto const fe = ue.newFuncEmitter(makeStaticString("async_region_tc_limit"));
  fe->init(1, 1, AttrNone, nullptr, false);
  fe->retTypeConstraints = TypeIntersectionConstraint{TypeConstraint{}};
  fe->recordSourceLocation(HPHP::Location::Range{1, 1, 1, 1}, 0);
  fe->emitOp(Op::Null);
  fe->emitOp(Op::RetC);
  fe->emitByte(static_cast<uint8_t>(VerifyRetKind::None));
  fe->maxStackCells = 1;
  fe->finish();
  ue.finish();
  auto const unit = ue.create().release();
  SCOPE_EXIT { unit->startDestroy(); };
  ASSERT_EQ(1, unit->funcs().size());
  auto const func = unit->funcs().front();
  auto const sk = SrcKey{func, 0, false, SrcKey::FuncEntryTag{}};
  auto const srcRec = tc::createSrcRec(sk, SBInvOffset{0});
  ASSERT_NE(nullptr, srcRec);

  if (!globalProfData()) processInitProfData();
  requestInitProfData();
  auto const pd = profData();
  ASSERT_NE(nullptr, pd);

  auto const enqueue = [&] {
    mcgen::enqueueAsyncTranslateRequest(TransKind::Profile, sk, [&] {
      return RegionContext{sk, SBInvOffset{0}};
    }, srcRec->numTrans());
    mcgen::waitForAsyncTranslationWorkerThreadsToEmpty();
  };
  // This chain is legal while profiling, but exceeds the live limit.
  for (int i = 0; i < 3; ++i) {
    enqueue();
    ASSERT_EQ(i + 1, srcRec->numTrans());
  }
  ASSERT_TRUE(pd->profiling(func));
  ASSERT_FALSE(pd->optimized(func));
  ASSERT_EQ(3, pd->funcProfTransIDs(func).size());

  // Model a queued profiling job whose worker observes a full TC. It must
  // install the interpreter fallback before checking the smaller live limit.
  Cfg::Jit::MaxLiveMainUsage = 0;
  enqueue();
  EXPECT_EQ(3, srcRec->numTrans());
  EXPECT_EQ(tc::ustubs().handleInterpMainFuncEntryNoTranslate,
            func->getFuncEntry());
}

TEST(MCGenAsync, FullTCRejectsQueuedProfileBeforeLiveTranslationLimit) {
  auto const oldStyle = GTEST_FLAG_GET(death_test_style);
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  SCOPE_EXIT { GTEST_FLAG_SET(death_test_style, oldStyle); };
  ASSERT_EXIT({
    std::thread{[] {
      HphpSessionAndThread session{Treadmill::SessionKind::UnitTests};
      checkAsyncRegionAtTCLimit();
    }}.join();
    auto const result = testing::UnitTest::GetInstance()
      ->current_test_info()->result();
    for (int i = 0; i < result->total_part_count(); ++i) {
      auto const& part = result->GetTestPartResult(i);
      if (!part.failed()) continue;
      std::fprintf(stderr, "%s:%d\n%s\n",
                   part.file_name() ? part.file_name() : "unknown",
                   part.line_number(), part.message());
    }
    std::fflush(stderr);
    std::_Exit(testing::Test::HasFailure() ? 1 : 0);
  }, testing::ExitedWithCode(0), "");
}

void checkAsyncRegionEmissionOverflow() {
  Cfg::Jit::PGO = true;
  Cfg::Jit::Concurrently = 1;
  Cfg::Jit::EnableConcurrentCodeViews = false;
  Cfg::Jit::ProfileThreshold = 0;
  Cfg::Jit::MaxRegionInstrs = 512;
  Cfg::Jit::RetranslateAllRequest = 0;
  Cfg::Jit::RetranslateAllSeconds = 0;
  Cfg::Eval::EnableReusableTC = false;
  Cfg::Eval::EnableAsyncJIT = true;
  Cfg::Eval::AsyncJitWorkerThreads = 1;
  Cfg::Eval::ThreadTCMainBufferSize = 1024;

  UnitEmitter ue{
    SHA1{309}, SHA1{310}, RepoOptions::defaults().packageInfo()
  };
  ue.m_filepath = makeStaticString("mcgen-async-emission-overflow.php");
  auto const fe = ue.newFuncEmitter(makeStaticString("async_emission_overflow"));
  fe->init(1, 1, AttrNone, nullptr, false);
  fe->retTypeConstraints = TypeIntersectionConstraint{TypeConstraint{}};
  fe->recordSourceLocation(HPHP::Location::Range{1, 1, 1, 1}, 0);
  // Side effects keep this region larger than the worker's local code buffer.
  for (int i = 0; i < 128; ++i) {
    fe->emitOp(Op::Int);
    fe->emitInt64(i);
    fe->emitOp(Op::Print);
    fe->emitOp(Op::PopC);
  }
  fe->emitOp(Op::Null);
  fe->emitOp(Op::RetC);
  fe->emitByte(static_cast<uint8_t>(VerifyRetKind::None));
  fe->maxStackCells = 1;
  fe->finish();
  ue.finish();
  auto const unit = ue.create().release();
  SCOPE_EXIT { unit->startDestroy(); };
  auto const func = unit->funcs().front();
  auto const sk = SrcKey{func, 0, false, SrcKey::FuncEntryTag{}};
  auto const srcRec = tc::createSrcRec(sk, SBInvOffset{0});
  ASSERT_NE(nullptr, srcRec);
  ASSERT_FALSE(tc::tcIsFull());

  if (!globalProfData()) processInitProfData();
  requestInitProfData();
  auto const pd = profData();
  ASSERT_NE(nullptr, pd);
  auto const before = pd->numTransRecs();
  mcgen::enqueueAsyncTranslateRequest(TransKind::Profile, sk, [&] {
    return RegionContext{sk, SBInvOffset{0}};
  }, srcRec->numTrans());
  mcgen::waitForAsyncTranslationWorkerThreadsToEmpty();

  // Code generation was attempted, but no translation was published. Local
  // buffer exhaustion must stop retries without disabling the shared TC.
  EXPECT_EQ(before + 1, pd->numTransRecs());
  EXPECT_EQ(0, srcRec->numTrans());
  EXPECT_FALSE(tc::tcIsFull());
  EXPECT_EQ(tc::ustubs().handleInterpMainFuncEntryNoTranslate,
            func->getFuncEntry());
}

TEST(MCGenAsync, CachesPermanentRegionEmissionFailure) {
  auto const oldStyle = GTEST_FLAG_GET(death_test_style);
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  SCOPE_EXIT { GTEST_FLAG_SET(death_test_style, oldStyle); };
  ASSERT_EXIT({
    std::thread{[] {
      HphpSessionAndThread session{Treadmill::SessionKind::UnitTests};
      checkAsyncRegionEmissionOverflow();
    }}.join();
    auto const result = testing::UnitTest::GetInstance()
      ->current_test_info()->result();
    for (int i = 0; i < result->total_part_count(); ++i) {
      auto const& part = result->GetTestPartResult(i);
      if (!part.failed()) continue;
      std::fprintf(stderr, "%s:%d\n%s\n",
                   part.file_name() ? part.file_name() : "unknown",
                   part.line_number(), part.message());
    }
    std::fflush(stderr);
    std::_Exit(testing::Test::HasFailure() ? 1 : 0);
  }, testing::ExitedWithCode(0), "");
}

}
}
