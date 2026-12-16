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

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <thread>

#include <folly/ScopeGuard.h>
#include <gtest/gtest.h>

#include "hphp/runtime/base/execution-context.h"
#include "hphp/runtime/base/program-functions.h"
#include "hphp/runtime/base/type-variant.h"
#include "hphp/runtime/vm/as.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/jit/prof-data.h"
#include "hphp/runtime/vm/jit/srcdb.h"
#include "hphp/runtime/vm/jit/tc.h"
#include "hphp/runtime/vm/unit-emitter.h"
#include "hphp/runtime/vm/unit.h"
#include "hphp/util/configs/eval.h"
#include "hphp/util/configs/jit.h"
#include "hphp/util/configs/server.h"
#include "hphp/util/jemalloc-util.h"
#include "hphp/util/rds-local.h"

namespace HPHP::jit {
namespace {

void checkProfilingCounterLifetime() {
#ifdef USE_JEMALLOC
  const char* junk = nullptr;
  ASSERT_EQ(0, mallctlRead<const char*>("opt.junk", &junk));
  ASSERT_STREQ("free", junk);
#endif

  // The re-exec child isolates process-global JIT configuration and retirement.
  Cfg::Jit::Enabled = true;
  Cfg::Jit::PGO = true;
  Cfg::Jit::ProfileThreshold = 0;
  Cfg::Jit::Concurrently = 1;
  Cfg::Jit::RetranslateAllRequest = 0;
  Cfg::Jit::RetranslateAllSeconds = 0;
  Cfg::Jit::ContProfCaptureEnabled = false;
  Cfg::Eval::EnableAsyncJIT = false;
  Cfg::Eval::EnableAsyncJITProfile = false;
  Cfg::Eval::EnableReusableTC = false;
  Cfg::Eval::KeepProfData = false;
  Cfg::Server::Mode = false;
  RID().updateJit();
  ASSERT_TRUE(RID().getJit());
  ASSERT_TRUE(rds::local::tcCheck());
  if (!globalProfData()) processInitProfData();
  requestInitProfData();
  auto const pd = profData();
  ASSERT_NE(nullptr, pd);
  pd->resetCounters(1000);

  auto const emitter = assemble_string(
    ".function N profile_counter_lifetime_4c9e() {\n"
    "  Int 17\n  RetC None\n}\n",
    "profile-counter-lifetime.php", SHA1{uint64_t{47}}, nullptr,
    RepoOptions::defaults().packageInfo(), UnitEmitterAttributes::defaults(),
    false
  );
  ASSERT_NE(nullptr, emitter);
  ASSERT_FALSE(emitter->m_fatalUnit);
  auto const unit = emitter->create().release();
  SCOPE_EXIT { unit->startDestroy(); };
  unit->merge();
  ASSERT_EQ(1, unit->funcs().size());
  auto const func = unit->funcs().front();
  auto const invoke = [&] {
    auto const result = Variant::attach(g_context->invokeFuncFew(
      func, nullptr, 0, nullptr, nullptr, RuntimeCoeffects::fixme(), false
    ));
    return result.toInt64();
  };
  ASSERT_EQ(17, invoke());
  ASSERT_TRUE(pd->profiling(func));
  ASSERT_FALSE(pd->optimized(func));

  auto const start = SrcKey{func, 0, false, SrcKey::FuncEntryTag{}};
  auto const ids = pd->funcProfTransIDs(func);
  auto const it = std::find_if(ids.begin(), ids.end(), [&](TransID id) {
    return pd->transRec(id)->srcKey() == start;
  });
  ASSERT_NE(ids.end(), it);
  auto const id = *it;
  auto const counter = pd->transCounterAddr(id);
  auto const before = *counter;
  ASSERT_GT(before, 1);
  ASSERT_EQ(17, invoke());
  ASSERT_EQ(before - 1, *counter);
  auto const entry = func->getFuncEntry();
  auto const srcRec = tc::findSrcRec(start);
  ASSERT_NE(nullptr, srcRec);
  ASSERT_EQ(srcRec->getTopTranslation(), entry);

  discardProfData(/* keepCounters */ true);
  ASSERT_EQ(nullptr, globalProfData());
  ASSERT_EQ(pd, profData());
  EXPECT_EQ(before - 1, *pd->transCounterAddr(id));
  EXPECT_EQ(1000 - (before - 1), pd->transCounter(id));
  bool graceComplete = false;
  Treadmill::enqueue([&] { graceComplete = true; });

  hphp_context_exit();
  hphp_session_exit();
  EXPECT_TRUE(graceComplete);
  hphp_session_init(Treadmill::SessionKind::UnitTests);
  RID().updateJit();
  ASSERT_EQ(nullptr, profData());
  ASSERT_EQ(entry, func->getFuncEntry());
  EXPECT_EQ(17, invoke());
  EXPECT_EQ(before - 2, *counter);
  EXPECT_EQ(entry, func->getFuncEntry());
}

TEST(ProfData, KeepsCountersForReachableProfilingCode) {
  auto const oldStyle = GTEST_FLAG_GET(death_test_style);
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  auto const oldConf = std::getenv("MALLOC_CONF");
  auto const savedConf = oldConf
    ? std::optional<std::string>{oldConf} : std::nullopt;
  auto const conf = savedConf ? *savedConf + ",junk:free" : "junk:free";
  SCOPE_EXIT {
    GTEST_FLAG_SET(death_test_style, oldStyle);
    if (savedConf) setenv("MALLOC_CONF", savedConf->c_str(), 1);
    else unsetenv("MALLOC_CONF");
  };
  ASSERT_EQ(0, setenv("MALLOC_CONF", conf.c_str(), 1));
  ASSERT_EXIT({
    // The test main thread initialized RDS locals before the TC layout. Finish
    // its session so it cannot pin the worker's retired profiling metadata.
    hphp_context_exit();
    hphp_session_exit();
    std::thread{[] {
      HphpSessionAndThread session{Treadmill::SessionKind::UnitTests};
      checkProfilingCounterLifetime();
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
