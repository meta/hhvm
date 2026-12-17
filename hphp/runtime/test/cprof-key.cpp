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

#include "hphp/runtime/vm/jit/cprof-key.h"

#include <memory>
#include <string>
#include <utility>

#include <folly/ScopeGuard.h>
#include <gtest/gtest.h>

#include "hphp/runtime/base/runtime-option.h"
#include "hphp/runtime/base/string-data.h"
#include "hphp/runtime/vm/as.h"
#include "hphp/runtime/vm/class.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/named-entity.h"
#include "hphp/runtime/vm/preclass.h"
#include "hphp/runtime/vm/unit-emitter.h"
#include "hphp/runtime/vm/unit.h"
#include "hphp/system/systemlib.h"
#include "hphp/util/configs/server.h"
#include "hphp/util/sha1.h"

namespace HPHP::jit::cprof {
namespace {

constexpr auto kUnitPath = "hphp/runtime/test/cont-prof-key-test.php";
constexpr auto kSourceRoot = "/tmp/cont-prof-source-root/";
constexpr auto kAbsoluteUnitPath =
  "/tmp/cont-prof-source-root/hphp/runtime/test/cont-prof-key-test.php";

constexpr auto kHhas = R"HHAS(
.function N cont_prof_key_round_trip_test_5f4a7e8b() {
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
    kAbsoluteUnitPath,
    SHA1{"1111111111111111111111111111111111111111"},
    nullptr,
    RepoOptions::defaults().packageInfo(),
    UnitEmitterAttributes::defaults(),
    false
  );
  if (!emitter || emitter->m_fatalUnit) return nullptr;
  return TestUnit{emitter->create().release()};
}

ContProfFuncKey exampleKey() {
  ContProfFuncKey key{};
  key.resolutionUnitPath = "src/example.php";
  key.bytecodeUnitHash = SHA1{uint64_t{1}};
  key.functionName = "example";
  return key;
}

TEST(ContProfKey, EqualityAndOrdering) {
  auto const key = exampleKey();
  auto same = key;

  EXPECT_TRUE(key == same);
  EXPECT_FALSE(key < same);
  EXPECT_FALSE(same < key);

  auto differentName = key;
  differentName.functionName = "later";
  EXPECT_FALSE(key == differentName);
  EXPECT_TRUE(key < differentName);

  auto differentHash = key;
  differentHash.bytecodeUnitHash = SHA1{uint64_t{2}};
  EXPECT_FALSE(key == differentHash);
}

TEST(ContProfKey, RejectsInvalidPaths) {
  auto const oldSourceRoot =
    std::exchange(Cfg::Server::SourceRoot, kSourceRoot);
  SCOPE_EXIT { Cfg::Server::SourceRoot = oldSourceRoot; };

  auto unit = makeTestUnit();
  ASSERT_NE(nullptr, unit);
  ASSERT_EQ(1, unit->funcs().size());

  auto const func = unit->funcs()[0];
  unit->merge();

  auto const validKey = makeContProfFuncKey(*func);
  ASSERT_TRUE(validKey);
  EXPECT_TRUE(isValidContProfFuncKey(*validKey));

  auto key = *validKey;

  for (auto const path : {
         "",
         "/absolute.php",
         ".",
         "..",
         "src/../example.php",
         "src//example.php",
         "src\\example.php",
         "src/",
         "/:systemlib/../example.php",
         "/:systemlib//example.php",
         "/:systemlib/",
    }) {
    key.resolutionUnitPath = path;
    EXPECT_FALSE(isValidContProfFuncKey(key));
    EXPECT_EQ(nullptr, resolveContProfFunc(key, *unit));
  }

  key = *validKey;
  key.bytecodeUnitPath = "../bytecode.php";
  EXPECT_FALSE(isValidContProfFuncKey(key));
  EXPECT_EQ(nullptr, resolveContProfFunc(key, *unit));
}

TEST(ContProfKey, BuildsAndResolvesFunction) {
  auto const oldSourceRoot =
    std::exchange(Cfg::Server::SourceRoot, kSourceRoot);
  SCOPE_EXIT { Cfg::Server::SourceRoot = oldSourceRoot; };

  auto unit = makeTestUnit();
  ASSERT_NE(nullptr, unit);
  ASSERT_EQ(1, unit->funcs().size());

  auto const func = unit->funcs()[0];
  ASSERT_FALSE(func->isBuiltin());
  ASSERT_EQ(kAbsoluteUnitPath, unit->origFilepath()->toCppString());
  ASSERT_NE(SHA1{}, unit->bcSha1());

  unit->merge();

  auto const key = makeContProfFuncKey(*func);
  ASSERT_TRUE(key);
  EXPECT_EQ(kUnitPath, key->resolutionUnitPath);
  EXPECT_FALSE(key->bytecodeUnitPath);

  EXPECT_EQ(func, resolveContProfFunc(*key, *unit));

  Cfg::Server::SourceRoot = "/tmp/cont-prof-source";
  EXPECT_FALSE(makeContProfFuncKey(*func));
  Cfg::Server::SourceRoot = "relative/source/root";
  EXPECT_FALSE(makeContProfFuncKey(*func));
  Cfg::Server::SourceRoot = kSourceRoot;

  auto mismatched = *key;
  mismatched.bytecodeUnitHash = SHA1{uint64_t{2}};
  EXPECT_EQ(nullptr, resolveContProfFunc(mismatched, *unit));
}

TEST(ContProfKey, BuildsAndResolvesNullConstructor) {
  auto const func = SystemLib::s_nullCtor;
  ASSERT_NE(nullptr, func);
  ASSERT_FALSE(func->isMethod());
  ASSERT_FALSE(func->isBuiltin());
  EXPECT_EQ("86ctor", func->name()->toCppString());
  EXPECT_EQ(nullptr, Func::lookup(func->name()));
  ASSERT_TRUE(func->unit()->isSystemLib());

  auto const key = makeContProfFuncKey(*func);
  ASSERT_TRUE(key);
  EXPECT_FALSE(key->className);
  EXPECT_FALSE(key->closureContextName);
  EXPECT_FALSE(key->bytecodeUnitPath);
  EXPECT_EQ(func, resolveContProfFunc(*key, *func->unit()));

  auto wrongUnit = *key;
  wrongUnit.resolutionUnitPath = "/:cont-prof-wrong-unit.php";
  ASSERT_TRUE(isValidContProfFuncKey(wrongUnit));
  EXPECT_EQ(nullptr, resolveContProfFunc(wrongUnit, *func->unit()));

  auto stale = *key;
  stale.bytecodeUnitHash = SHA1{uint64_t{2}};
  EXPECT_EQ(nullptr, resolveContProfFunc(stale, *func->unit()));
}

TEST(ContProfKey, BuildsAndResolvesBuiltins) {
  auto const native = Func::lookup(makeStaticString("strrev"));
  auto const hack = Func::lookup(makeStaticString("HH\\invariant"));
  auto const cls = Class::lookup(makeStaticString("Exception"));
  ASSERT_NE(nullptr, native);
  ASSERT_NE(nullptr, hack);
  ASSERT_NE(nullptr, cls);
  auto const method = cls->lookupMethod(makeStaticString("getMessage"));
  ASSERT_NE(nullptr, method);
  ASSERT_TRUE(native->isCPPBuiltin());
  ASSERT_FALSE(hack->isCPPBuiltin());
  ASSERT_FALSE(method->isCPPBuiltin());

  auto const oldSourceRoot =
    std::exchange(Cfg::Server::SourceRoot, kSourceRoot);
  SCOPE_EXIT { Cfg::Server::SourceRoot = oldSourceRoot; };

  for (auto const func : {native, hack, method}) {
    SCOPED_TRACE(func->fullName()->data());
    ASSERT_TRUE(func->isBuiltin());
    ASSERT_TRUE(func->unit()->isSystemLib());
    auto const key = makeContProfFuncKey(*func);
    ASSERT_TRUE(key);
    EXPECT_EQ(func->unit()->origFilepath()->toCppString(),
              key->bytecodeUnitPath.value_or(key->resolutionUnitPath));
    auto const unit = func->isMethod()
      ? func->implCls()->preClass()->unit() : func->unit();
    EXPECT_EQ(func, resolveContProfFunc(*key, *unit));

    Cfg::Server::SourceRoot = "/different/source/root/";
    EXPECT_EQ(key, makeContProfFuncKey(*func));

    auto stale = *key;
    stale.bytecodeUnitHash = SHA1{uint64_t{2}};
    EXPECT_EQ(nullptr, resolveContProfFunc(stale, *unit));
  }
}

}
}
