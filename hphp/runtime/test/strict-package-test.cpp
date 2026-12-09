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

#include "hphp/runtime/base/runtime-option.h"
#include "hphp/runtime/base/static-string-table.h"
#include "hphp/runtime/vm/func-emitter.h"
#include "hphp/runtime/vm/preclass.h"
#include "hphp/runtime/vm/preclass-emitter.h"
#include "hphp/runtime/vm/unit-emitter.h"
#include "hphp/runtime/vm/unit.h"

#include "hphp/util/blob-encoder.h"

#include <gtest/gtest.h>

#include <memory>
#include <utility>

namespace HPHP {
namespace {

void returnNull(FuncEmitter& fe, Attr attrs) {
  fe.init(1, 1, attrs, nullptr, false);
  fe.retTypeConstraints = TypeIntersectionConstraint{TypeConstraint{}};
  fe.recordSourceLocation(HPHP::Location::Range{1, 1, 1, 1}, 0);
  fe.emitOp(Op::Null);
  fe.emitOp(Op::RetC);
  fe.emitByte(static_cast<uint8_t>(VerifyRetKind::None));
  fe.maxStackCells = 1;
  fe.finish();
}

// A function `f` and a class `C` with a method `m`.
std::unique_ptr<UnitEmitter> makeUnit(UnitEmitterAttributes attributes) {
  auto unit = std::make_unique<UnitEmitter>(
    SHA1{1}, SHA1{2}, RepoOptions::defaults().packageInfo()
  );
  unit->m_filepath = makeStaticString("C.php");
  returnNull(*unit->newFuncEmitter(makeStaticString("f")), AttrNone);
  auto const pce = unit->newPreClassEmitter("C");
  pce->init(
    1, 1, AttrNone, staticEmptyString(), staticEmptyString(), false
  );
  auto const method = unit->newMethodEmitter(makeStaticString("m"), pce);
  returnNull(*method, AttrPublic);
  EXPECT_TRUE(pce->addMethod(method));
  applyUnitAttributes(*unit, attributes);
  unit->finish();
  return unit;
}

Func* methodM(const Unit& unit) {
  return unit.preclasses().front()->lookupMethod(makeStaticString("m"));
}

TEST(StrictPackageTest, ProjectsStrictPackageOntoClasses) {
  auto strict = makeUnit(UnitEmitterAttributes{makeStaticString("p"), false});
  EXPECT_TRUE(strict->preclasses().front()->attrs() & AttrInStrictPackage);

  auto loose = makeUnit(UnitEmitterAttributes::defaults());
  EXPECT_FALSE(loose->preclasses().front()->attrs() & AttrInStrictPackage);
}

TEST(StrictPackageTest, ProjectsErrorPolicyOntoRuntimeUnit) {
  auto enforced = makeUnit(UnitEmitterAttributes{makeStaticString("p"), true});
  EXPECT_TRUE(
    enforced->create()->shouldRaiseStrictPackageDynamicClassLoadError()
  );

  auto noticeOnly =
    makeUnit(UnitEmitterAttributes{makeStaticString("p"), false});
  EXPECT_FALSE(
    noticeOnly->create()->shouldRaiseStrictPackageDynamicClassLoadError()
  );
}

TEST(StrictPackageTest, RecordsStrictPackageOnUnitAndFunctions) {
  auto const package = makeStaticString("p");
  auto emitter = makeUnit(UnitEmitterAttributes{package, false});
  std::unique_ptr<Unit> unit{emitter->create()};
  EXPECT_EQ(unit->strictPackage(), package);
  for (auto const func : {unit->funcs().front(), methodM(*unit)}) {
    EXPECT_EQ(func->strictPackage(), package);
    // The function defers to its unit rather than storing the package.
    EXPECT_FALSE(func->hasExtendedSharedData());
  }
}

TEST(StrictPackageTest, KeepsTheStrictPackageOfAMovedFunction) {
  auto emitter = makeUnit(UnitEmitterAttributes::defaults());
  // As HHBBC leaves a trait method it flattens into this unit.
  auto const trait = makeStaticString("trait");
  emitter->fevec().front()->strictPackage = trait;
  std::unique_ptr<Unit> unit{emitter->create()};

  EXPECT_EQ(unit->strictPackage(), nullptr);
  EXPECT_EQ(unit->funcs().front()->strictPackage(), trait);
}

TEST(StrictPackageTest, PreservesProjectionsThroughSerialization) {
  auto const package = makeStaticString("p");
  auto unit = makeUnit(UnitEmitterAttributes{package, true});

  UnitEmitterSerdeWrapper encoded{std::move(unit)};
  BlobEncoder encoder;
  encoded.serde(encoder);

  UnitEmitterSerdeWrapper decoded;
  BlobDecoder decoder{encoder.data(), encoder.size()};
  decoded.serde(decoder);
  decoder.assertDone();

  ASSERT_NE(decoded.m_ue, nullptr);
  decoded.m_ue->finish();
  EXPECT_TRUE(
    decoded.m_ue->preclasses().front()->attrs() & AttrInStrictPackage
  );
  std::unique_ptr<Unit> created{decoded.m_ue->create()};
  EXPECT_TRUE(created->shouldRaiseStrictPackageDynamicClassLoadError());
  EXPECT_EQ(created->strictPackage(), package);
  EXPECT_EQ(created->funcs().front()->strictPackage(), package);
}

TEST(StrictPackageTest, MarksEveryFunctionUnderALoaderPath) {
  auto const marked = [] (UnitEmitterAttributes attributes) {
    auto const unit = makeUnit(attributes);
    auto const method = unit->preclasses().front()->methods().front();
    return std::make_pair(
      bool(unit->fevec().front()->attrs & AttrLoadStrictPackages),
      bool(method->attrs & AttrLoadStrictPackages)
    );
  };
  EXPECT_EQ(marked(UnitEmitterAttributes{nullptr, false, true}),
            std::make_pair(true, true));
  EXPECT_EQ(marked(UnitEmitterAttributes{makeStaticString("p"), true}),
            std::make_pair(false, false));
}

TEST(StrictPackageTest, ComputesDiagnosticGateForDeployments) {
  PackageInfo packageInfo;
  packageInfo.m_packages.emplace("loose", PackageInfo::Package{});
  packageInfo.m_packages.emplace("strict", PackageInfo::Package{});
  packageInfo.m_packages.at("strict").m_enable_strict_isolation = true;
  packageInfo.m_implicitPackageFamilies.emplace(
    "family", PackageInfo::ImplicitPackageFamily{"families/", {}, {}}
  );
  packageInfo.m_implicitDeployments.emplace(
    "family", PackageInfo::Deployment{}
  );
  packageInfo.m_deployments.emplace(
    "loose_only",
    PackageInfo::Deployment{{"loose"}, {}}
  );
  packageInfo.m_deployments.emplace(
    "strict_hard",
    PackageInfo::Deployment{{"strict"}, {}}
  );
  packageInfo.m_deployments.emplace(
    "strict_soft",
    PackageInfo::Deployment{{}, {"family.member"}}
  );

  EXPECT_FALSE(packageInfo.canReportStrictDynamicReference("loose_only"));
  EXPECT_FALSE(packageInfo.canReportStrictDynamicReference("missing"));
  EXPECT_TRUE(packageInfo.canReportStrictDynamicReference("strict_hard"));
  EXPECT_TRUE(packageInfo.canReportStrictDynamicReference("strict_soft"));
  EXPECT_TRUE(packageInfo.canReportStrictDynamicReference("family"));
  EXPECT_TRUE(packageInfo.canReportStrictDynamicReference({}));
}

} // namespace
} // namespace HPHP
