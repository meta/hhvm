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

#include <gtest/gtest.h>

#include <algorithm>
#include <folly/ScopeGuard.h>

#include "hphp/runtime/base/static-string-table.h"
#include "hphp/runtime/vm/func-emitter.h"
#include "hphp/runtime/vm/jit/irgen-internal.h"
#include "hphp/runtime/vm/jit/irgen.h"
#include "hphp/runtime/vm/unit-emitter.h"
#include "hphp/runtime/vm/unit.h"
#include "hphp/util/configs/eval.h"
#include "hphp/util/configs/repo.h"

namespace HPHP::jit {
namespace {

bool containsOpcode(const Block* block, Opcode op) {
  return std::any_of(block->begin(), block->end(), [op] (const auto& inst) {
    return inst.is(op);
  });
}

void checkColdBranches(bool async) {
  UnitEmitter ue{
    SHA1{303}, SHA1{304}, RepoOptions::defaults().packageInfo()
  };
  ue.m_filepath = makeStaticString("irgen-profile.php");
  auto const fe = ue.newFuncEmitter(makeStaticString("irgen_profile"));
  fe->init(1, 1, AttrNone, nullptr, false);
  fe->retTypeConstraints = TypeIntersectionConstraint{TypeConstraint{}};
  fe->recordSourceLocation(HPHP::Location::Range{1, 1, 1, 1}, 0);
  fe->emitOp(Op::Null);
  fe->emitOp(Op::RetC);
  fe->emitByte(static_cast<uint8_t>(VerifyRetKind::None));
  fe->maxStackCells = 1;
  fe->finish();
  ue.finish();
  std::unique_ptr<Unit> source{ue.create()};
  ASSERT_FALSE(source->funcs().empty());
  auto const sk = SrcKey{source->funcs().front(), 0, ResumeMode::None};
  TransContext context{TransIDSet{}, 0, TransKind::Profile, sk};
  IRUnit unit{context};
  irgen::IRGS env{unit, nullptr, 10, nullptr};
  auto const fp = irgen::gen(env, DefFP, DefFPData{std::nullopt});
  irgen::gen(env, DefFrameRelSP,
            DefStackData{SBInvOffset{0}, SBInvOffset{0}}, fp);

  auto const savedRepoAuth = Cfg::Repo::Authoritative;
  auto const savedAsyncProfile = Cfg::Eval::EnableAsyncJITProfile;
  SCOPE_EXIT {
    Cfg::Repo::Authoritative = savedRepoAuth;
    Cfg::Eval::EnableAsyncJITProfile = savedAsyncProfile;
  };
  Cfg::Repo::Authoritative = true;
  Cfg::Eval::EnableAsyncJITProfile = async;

  irgen::checkCold(env, 42);
  // Materialize the continuation so both successor edges can be inspected.
  irgen::gen(env, Conjure, TInt);

  auto const& check = unit.entry()->back();
  ASSERT_TRUE(check.is(CheckCold));
  ASSERT_NE(check.taken(), nullptr);
  ASSERT_NE(check.next(), nullptr);
  auto const request = async ? RetranslateOptAsync : ReqRetranslateOpt;
  // CheckCold takes its branch when the decremented counter is <= 0.
  EXPECT_TRUE(containsOpcode(check.taken(), request));
  EXPECT_FALSE(containsOpcode(check.next(), request));
}

TEST(IRGenProfile, AsyncOptimizationRequiresExhaustedCounter) {
  checkColdBranches(true);
}

TEST(IRGenProfile, SyncOptimizationRequiresExhaustedCounter) {
  checkColdBranches(false);
}

}
}
