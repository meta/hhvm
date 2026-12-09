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

#include "hphp/compiler/deployment-resolution.h"

#include <folly/testing/TestUtil.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace HPHP {
namespace {

PackageInfo deploymentPackageInfo(const char* package) {
  PackageInfo info;
  info.m_deployments.emplace(
    "production", PackageInfo::Deployment{{package}, {}}
  );
  return info;
}

PackageInfo implicitPackageInfo() {
  PackageInfo info;
  PackageInfo::ImplicitPackageFamily family;
  family.m_path = "www/prototypes/";
  info.m_implicitPackageFamilies.emplace("prototypes", std::move(family));
  info.m_implicitDeployments.emplace(
    "prototypes",
    PackageInfo::Deployment{}
  );
  return info;
}

TEST(DeploymentResolutionTest, ResolvesExplicitDeployments) {
  PackageInfo info;
  PackageInfo::Deployment deployment;
  deployment.m_packages.emplace("prod");
  info.m_deployments.emplace("production", std::move(deployment));

  auto const resolved =
    resolveActiveDeployment(info, "production", {});
  ASSERT_TRUE(resolved.has_value());
  EXPECT_EQ(resolved->getDeployKind("prod"), DeployKind::Hard);
}

TEST(DeploymentResolutionTest, RejectsSelectedPackagesForExplicitDeployment) {
  auto const info = deploymentPackageInfo("prod");
  EXPECT_THROW(
    resolveActiveDeployment(info, "production", {"foo"}),
    std::runtime_error
  );
}

TEST(DeploymentResolutionTest, ResolvesNoDeploymentForUndeclaredName) {
  auto const info = implicitPackageInfo();
  for (auto const name : {"", "unknown"}) {
    EXPECT_FALSE(
      resolveActiveDeployment(info, name, {"foo"}).has_value()
    ) << name;
  }
  EXPECT_FALSE(resolveActiveDeployment(PackageInfo{}, "prototypes", {"foo"})
                 .has_value());
}

// PACKAGES.toml rejects a deployment named after a family, but HHVM still
// loads a configuration that has errors.
TEST(DeploymentResolutionTest, ExplicitDeploymentTakesPrecedenceOverImplicitTemplate) {
  auto info = implicitPackageInfo();
  info.m_deployments.emplace(
    "prototypes", PackageInfo::Deployment{{"prod"}, {}}
  );

  auto const resolved = resolveActiveDeployment(info, "prototypes", {});
  ASSERT_TRUE(resolved.has_value());
  EXPECT_EQ(resolved->getDeployKind("prod"), DeployKind::Hard);
  EXPECT_EQ(resolved->getDeployKind("prototypes"), DeployKind::NotDeployed);
  EXPECT_THROW(
    resolveActiveDeployment(info, "prototypes", {"foo"}),
    std::runtime_error
  );
}

TEST(DeploymentResolutionTest, ResolvesImplicitDeployments) {
  PackageInfo info;
  PackageInfo::ImplicitPackageFamily family;
  family.m_includes.emplace("intern");
  family.m_includes.emplace("prod");
  family.m_soft_includes.emplace("soft");
  info.m_implicitPackageFamilies.emplace("prototypes", std::move(family));
  PackageInfo::Deployment deploymentTemplate;
  deploymentTemplate.m_packages.emplace("intern");
  deploymentTemplate.m_packages.emplace("prod");
  deploymentTemplate.m_soft_packages.emplace("soft");
  info.m_implicitDeployments.emplace(
    "prototypes",
    std::move(deploymentTemplate)
  );

  auto const deployment = resolveActiveDeployment(info, "prototypes",
    {"alpha", "beta"}
  );
  ASSERT_TRUE(deployment.has_value());
  EXPECT_EQ(deployment->getDeployKind("prototypes.alpha"), DeployKind::Hard);
  EXPECT_EQ(deployment->getDeployKind("prototypes.beta"), DeployKind::Hard);
  EXPECT_EQ(deployment->getDeployKind("intern"), DeployKind::Hard);
  EXPECT_EQ(deployment->getDeployKind("prod"), DeployKind::Hard);
  EXPECT_EQ(deployment->getDeployKind("soft"), DeployKind::Soft);
  EXPECT_EQ(
    deployment->getDeployKind("prototypes.gamma"),
    DeployKind::NotDeployed
  );
}

// The whole family is deployed as the family itself: hphp matches every
// member's files through the family's path, so no member names are added.
TEST(DeploymentResolutionTest, ResolvesAnImplicitDeploymentFamilyToAllMembers) {
  auto const deployment =
    resolveActiveDeployment(implicitPackageInfo(), "prototypes", {});
  ASSERT_TRUE(deployment.has_value());
  EXPECT_EQ(deployment->getDeployKind("prototypes"), DeployKind::Hard);
}

// A template may list members of its own family to deploy them whatever the
// selection.
TEST(DeploymentResolutionTest, KeepsTemplateMembersOfTheFamily) {
  auto info = implicitPackageInfo();
  info.m_implicitDeployments.at("prototypes").m_packages.emplace(
    "prototypes.core"
  );

  auto const deployment = resolveActiveDeployment(info, "prototypes", {"alpha"});
  ASSERT_TRUE(deployment.has_value());
  EXPECT_EQ(deployment->getDeployKind("prototypes.core"), DeployKind::Hard);
  EXPECT_EQ(deployment->getDeployKind("prototypes.alpha"), DeployKind::Hard);
  EXPECT_EQ(
    deployment->getDeployKind("prototypes.beta"),
    DeployKind::NotDeployed
  );
}

TEST(DeploymentResolutionTest, RejectsInvalidImplicitDeploymentMembers) {
  auto const info = implicitPackageInfo();
  for (auto const member : {
         "", "1beta", "gamma,delta", "epsilon-zeta", "other.eta", "\xff"
       }) {
    EXPECT_FALSE(
      resolveActiveDeployment(info, "prototypes", {"alpha", member})
        .has_value()
    ) << member;
  }
}

TEST(DeploymentResolutionTest, RejectsUnknownImplicitDeployments) {
  auto const info = implicitPackageInfo();
  EXPECT_FALSE(
    resolveActiveDeployment(info, "unknown", {}).has_value()
  );
}

TEST(DeploymentResolutionTest, ChecksDeploymentSelection) {
  folly::test::TemporaryDirectory temp{"implicit-package-selection"};
  auto const root = std::filesystem::path{temp.path().native()};
  std::filesystem::create_directories(root / "www/prototypes/alpha");

  auto info = implicitPackageInfo();
  info.m_deployments.emplace("production", PackageInfo::Deployment{});

  auto const errorFor = [&] (
      std::string_view deployment,
      const std::vector<std::string>& selection) {
    return checkDeploymentSelection(info, deployment, selection, root);
  };
  auto const expectError = [&] (
      std::string_view deployment,
      const std::vector<std::string>& selection,
      std::string_view expected) {
    auto const error = errorFor(deployment, selection);
    ASSERT_TRUE(error.has_value()) << deployment;
    EXPECT_NE(error->find(expected), std::string::npos) << *error;
  };

  EXPECT_FALSE(errorFor("prototypes", {"alpha"}).has_value());
  EXPECT_FALSE(errorFor("prototypes", {}).has_value());
  EXPECT_FALSE(errorFor("production", {}).has_value());
  EXPECT_FALSE(errorFor("", {}).has_value());

  expectError("prototypes", {"alpha", "missing"}, "prototypes.missing");
  expectError("prototypes", {"../prototypes"}, "'../prototypes'");
  expectError("production", {"alpha"}, "is set to 'production'");
  expectError("unknown", {"alpha"}, "is set to 'unknown'");
  expectError("", {"alpha"}, "is set to ''");
}

} // namespace
} // namespace HPHP
