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

#include "hphp/runtime/base/package.h"
#include "hphp/runtime/base/program-functions.h"
#include "hphp/runtime/base/runtime-option.h"
#include "hphp/runtime/base/static-string-table.h"
#include "hphp/runtime/base/unit-cache.h"
#include "hphp/runtime/vm/unit-emitter-attributes.h"
#include "hphp/util/configs/eval.h"
#include "hphp/util/configs/repo.h"
#include "hphp/util/configs/server.h"

#include <folly/ScopeGuard.h>
#include <folly/testing/TestUtil.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace HPHP {
namespace {

struct ActiveDeploymentConfig {
  bool serverMode = std::exchange(Cfg::Server::Mode, false);
  bool repoAuthoritative = std::exchange(Cfg::Repo::Authoritative, false);
  std::string name = std::exchange(Cfg::Eval::ActiveDeployment, "production");
  std::vector<std::string> selectedPackages =
    std::exchange(Cfg::Eval::SelectImplicitPackage, {});

  ~ActiveDeploymentConfig() {
    Cfg::Server::Mode = serverMode;
    Cfg::Repo::Authoritative = repoAuthoritative;
    Cfg::Eval::ActiveDeployment = std::move(name);
    Cfg::Eval::SelectImplicitPackage = std::move(selectedPackages);
  }
};

PackageInfo deploymentPackageInfo(const char* package) {
  PackageInfo info;
  info.m_deployments.emplace(
    "production", PackageInfo::Deployment{{package}, {}}
  );
  return info;
}

TEST(PackageInfoTest, ClearsActiveDeploymentBetweenRequests) {
  ActiveDeploymentConfig config;
  Cfg::Server::Mode = true;
  std::thread{[] {
    hphp_thread_init();
    SCOPE_EXIT { hphp_thread_exit(); };
    auto const first = deploymentPackageInfo("prod");
    auto const second = deploymentPackageInfo("intern");
    {
      HphpSession request{Treadmill::SessionKind::UnitTests};
      EXPECT_EQ(&first.deployments().at("production"), first.getActiveDeployment());
    }
    {
      HphpSession request{Treadmill::SessionKind::UnitTests};
      EXPECT_EQ(&second.deployments().at("production"), second.getActiveDeployment());
    }
  }}.join();
}

TEST(PackageInfoTest, ClearsMissingActiveDeploymentBetweenRequests) {
  ActiveDeploymentConfig config;
  Cfg::Server::Mode = true;
  std::thread{[] {
    hphp_thread_init();
    SCOPE_EXIT { hphp_thread_exit(); };
    PackageInfo info;
    {
      HphpSession request{Treadmill::SessionKind::UnitTests};
      EXPECT_EQ(info.getActiveDeployment(), nullptr);
    }
    info.m_deployments.emplace(
      "production", PackageInfo::Deployment{{"intern"}, {}}
    );
    {
      HphpSession request{Treadmill::SessionKind::UnitTests};
      EXPECT_EQ(&info.deployments().at("production"), info.getActiveDeployment());
    }
  }}.join();
}

// Checks which names may be asked about at runtime.
TEST(PackageInfoTest, AllowsDeployedPackagesChecking) {
  PackageInfo info;
  info.m_packages.emplace("opted_in", PackageInfo::Package{});
  info.m_packages.at("opted_in").m_allow_deployed_packages_checking = true;
  info.m_packages.emplace("closed", PackageInfo::Package{});
  info.m_packages.emplace("contradictory", PackageInfo::Package{});
  info.m_packages.at("contradictory").m_enable_strict_isolation = true;
  info.m_packages.at("contradictory").m_allow_deployed_packages_checking = true;
  info.m_implicitPackageFamilies.emplace(
    "prototypes",
    PackageInfo::ImplicitPackageFamily{"families/", {}, {}}
  );

  auto const allows = [&] (const char* name) {
    return info.resolvePackagePolicy(name).allowDeployedPackagesChecking;
  };
  EXPECT_TRUE(allows("opted_in"));
  EXPECT_FALSE(allows("closed"));
  // Strict isolation wins over an opt-in the config parser rejected.
  EXPECT_FALSE(allows("contradictory"));
  // Implicit packages are strict-isolation, so neither the family nor a
  // member of it may be checked for.
  EXPECT_FALSE(allows("prototypes"));
  EXPECT_FALSE(allows("prototypes.example"));
  // An undeclared name stays checkable so a typo reports absent.
  EXPECT_TRUE(allows("neverdeclared"));
}

// Checks that config loading gates implicit families and reports strict status.
TEST(PackageInfoTest, LoadsImplicitPackageFamiliesOnlyWhenEnabled) {
  folly::test::TemporaryDirectory temp{"package-info"};
  auto const config = temp.path() / "PACKAGES.toml";
  std::ofstream out{config};
  out << R"(
[packages]
[packages.intern]
include_paths = ["//alpha/", "//www/"]
[packages.soft]

[packages.strict]
enable_strict_isolation = true

[packages.notice]
enable_strict_isolation = true
raise_dynamic_class_load_error = false

[packages.explicit_error]
enable_strict_isolation = true
raise_dynamic_class_load_error = true

[implicit_packages.prototypes]
path = "//www/prototypes/"
includes = ["intern"]
soft_includes = ["soft"]

[implicit_deployments.prototypes]
packages = ["intern"]
soft_packages = ["soft"]

[implicit_packages.notices]
path = "//www/notices/"
raise_dynamic_class_load_error = false

[implicit_packages.explicit_errors]
path = "//www/explicit-errors/"
raise_dynamic_class_load_error = true
)";
  out.close();

  auto const configPath = std::filesystem::path{config.native()};
  auto const enabled = PackageInfo::fromFile(configPath, true);
  ASSERT_EQ(enabled.implicitPackageFamilies().size(), 3);
  auto const& family = enabled.implicitPackageFamilies().at("prototypes");
  EXPECT_EQ(family.m_path, "www/prototypes/");
  EXPECT_TRUE(family.m_includes.contains("intern"));
  EXPECT_TRUE(family.m_soft_includes.contains("soft"));
  EXPECT_TRUE(family.m_raiseDynamicClassLoadError);
  EXPECT_FALSE(enabled.packages().contains("prototypes"));
  ASSERT_EQ(enabled.implicitDeployments().size(), 1);
  auto const& deployment = enabled.implicitDeployments().at("prototypes");
  EXPECT_TRUE(deployment.m_packages.contains("intern"));
  EXPECT_TRUE(deployment.m_soft_packages.contains("soft"));

  auto const disabled = PackageInfo::fromFile(configPath, false);
  EXPECT_TRUE(disabled.implicitPackageFamilies().empty());
  EXPECT_TRUE(disabled.implicitDeployments().empty());
  EXPECT_TRUE(disabled.packages().contains("intern"));
  EXPECT_TRUE(disabled.packages().contains("soft"));
  auto const strict = enabled.resolvePackagePolicy("strict");
  EXPECT_TRUE(strict.strictIsolation);
  EXPECT_TRUE(strict.raiseDynamicClassLoadError);

  auto const notice = enabled.resolvePackagePolicy("notice");
  EXPECT_TRUE(notice.strictIsolation);
  EXPECT_FALSE(notice.raiseDynamicClassLoadError);

  auto const explicitError =
    enabled.resolvePackagePolicy("explicit_error");
  EXPECT_TRUE(explicitError.strictIsolation);
  EXPECT_TRUE(explicitError.raiseDynamicClassLoadError);

  auto const intern = enabled.resolvePackagePolicy("intern");
  EXPECT_FALSE(intern.strictIsolation);
  EXPECT_FALSE(intern.raiseDynamicClassLoadError);

  auto const prototypes = enabled.resolvePackagePolicy("prototypes");
  EXPECT_TRUE(prototypes.strictIsolation);
  EXPECT_TRUE(prototypes.raiseDynamicClassLoadError);

  auto const prototypeMember =
    enabled.resolvePackagePolicy("prototypes.example");
  EXPECT_TRUE(prototypeMember.strictIsolation);
  EXPECT_TRUE(prototypeMember.raiseDynamicClassLoadError);

  auto const noticeMember = enabled.resolvePackagePolicy("notices.example");
  EXPECT_TRUE(noticeMember.strictIsolation);
  EXPECT_FALSE(noticeMember.raiseDynamicClassLoadError);

  auto const explicitErrorMember =
    enabled.resolvePackagePolicy("explicit_errors.example");
  EXPECT_TRUE(explicitErrorMember.strictIsolation);
  EXPECT_TRUE(explicitErrorMember.raiseDynamicClassLoadError);

  auto const unknown = enabled.resolvePackagePolicy("unknown");
  EXPECT_FALSE(unknown.strictIsolation);
  EXPECT_FALSE(unknown.raiseDynamicClassLoadError);

  std::vector<std::tuple<std::string, std::string, bool>>
    packageAndImplicitFamilyPathsInLookupOrder;
  for (auto const& entry :
       enabled.packageAndImplicitFamilyPathsInLookupOrder()) {
    packageAndImplicitFamilyPathsInLookupOrder.emplace_back(
      entry.m_path,
      entry.m_package,
      entry.m_isImplicit
    );
  }
  EXPECT_EQ(
    packageAndImplicitFamilyPathsInLookupOrder,
    (std::vector<std::tuple<std::string, std::string, bool>>{
      {"www/prototypes/", "prototypes", true},
      {"www/notices/", "notices", true},
      {"www/explicit-errors/", "explicit_errors", true},
      {"www/", "intern", false},
      {"alpha/", "intern", false},
    })
  );
}

TEST(PackageInfoTest, NonStrictPackageCannotRaiseDynamicReferenceError) {
  PackageInfo info;
  auto& package = info.m_packages["example"];
  package.m_raiseDynamicClassLoadError = true;

  auto const policy = info.resolvePackagePolicy("example");
  EXPECT_FALSE(policy.strictIsolation);
  EXPECT_FALSE(policy.raiseDynamicClassLoadError);
}

// Checks that strict-isolation metadata contributes to the package cache key.
TEST(PackageInfoTest, StrictIsolationChangesCacheMangle) {
  PackageInfo base;
  base.m_packages.emplace("example", PackageInfo::Package{});

  auto strict = base;
  strict.m_packages.at("example").m_enable_strict_isolation = true;

  EXPECT_NE(base.mangleForCacheKey(), strict.mangleForCacheKey());
}

TEST(PackageInfoTest, DynamicClassLoadErrorChangesCacheMangle) {
  PackageInfo base;
  base.m_packages.emplace("example", PackageInfo::Package{});
  base.m_packages.at("example").m_enable_strict_isolation = true;

  auto raises = base;
  raises.m_packages.at("example").m_raiseDynamicClassLoadError =
    true;

  EXPECT_NE(base.mangleForCacheKey(), raises.mangleForCacheKey());
}

// Loader paths decide unit attributes, so they must change the cache key.
TEST(PackageInfoTest, LoaderPathsChangeCacheMangle) {
  PackageInfo base;
  auto loader = base;
  loader.m_loaderPaths.emplace_back("loader/");

  EXPECT_NE(base.mangleForCacheKey(), loader.mangleForCacheKey());
}

// Checks that the cache key includes an empty implicit package family map.
TEST(PackageInfoTest, MangleIncludesEmptyImplicitFamilies) {
  PackageInfo info;
  info.m_packages.emplace("example", PackageInfo::Package{});

  EXPECT_EQ(
    info.mangleForCacheKey(),
    R"([{"example":{"allow_deployed_packages_checking":false,"enable_strict_isolation":false,"include_paths":[],"includes":[],"raise_dynamic_class_load_error":false,"soft_includes":[]}},{},[],{}])"
  );
}

// Checks that cache keys store explicit packages and implicit families separately.
TEST(PackageInfoTest, SeparatesImplicitFamiliesInCacheMangle) {
  PackageInfo info;
  info.m_packages.emplace("implicit_families", PackageInfo::Package{});
  info.m_implicitPackageFamilies.emplace(
    "prototypes",
    PackageInfo::ImplicitPackageFamily{"families/", {}, {}}
  );

  EXPECT_EQ(
    info.mangleForCacheKey(),
    R"([{"implicit_families":{"allow_deployed_packages_checking":false,"enable_strict_isolation":false,"include_paths":[],"includes":[],"raise_dynamic_class_load_error":false,"soft_includes":[]}},{"prototypes":{"includes":[],"path":"families/","raise_dynamic_class_load_error":false,"soft_includes":[]}},[],{}])"
  );
}

// Checks that changing any implicit package family field changes the cache key.
TEST(PackageInfoTest, EveryImplicitFamilyFieldChangesCacheMangle) {
  PackageInfo base;
  PackageInfo::ImplicitPackageFamily family;
  family.m_path = "www/prototypes/";
  family.m_includes.emplace("intern");
  family.m_soft_includes.emplace("soft");
  base.m_implicitPackageFamilies.emplace(
    "prototypes",
    std::move(family)
  );

  auto pathChanged = base;
  pathChanged.m_implicitPackageFamilies.at("prototypes").m_path =
    "www/other/";

  auto includesChanged = base;
  includesChanged.m_implicitPackageFamilies.at("prototypes")
    .m_includes.emplace("other");

  auto softIncludesChanged = base;
  softIncludesChanged.m_implicitPackageFamilies.at("prototypes")
    .m_soft_includes.emplace("other-soft");

  auto policyChanged = base;
  policyChanged.m_implicitPackageFamilies.at("prototypes")
    .m_raiseDynamicClassLoadError = true;

  auto const baseMangle = base.mangleForCacheKey();
  EXPECT_NE(baseMangle, pathChanged.mangleForCacheKey());
  EXPECT_NE(baseMangle, includesChanged.mangleForCacheKey());
  EXPECT_NE(baseMangle, softIncludesChanged.mangleForCacheKey());
  EXPECT_NE(baseMangle, policyChanged.mangleForCacheKey());
}

TEST(PackageInfoTest, ImplicitDeploymentChangesCacheMangle) {
  PackageInfo base;
  base.m_implicitDeployments.emplace(
    "prototypes",
    PackageInfo::Deployment{}
  );

  auto packagesChanged = base;
  packagesChanged.m_implicitDeployments.at("prototypes")
    .m_packages.emplace("intern");

  auto softPackagesChanged = base;
  softPackagesChanged.m_implicitDeployments.at("prototypes")
    .m_soft_packages.emplace("soft");

  auto const baseMangle = base.mangleForCacheKey();
  EXPECT_NE(baseMangle, packagesChanged.mangleForCacheKey());
  EXPECT_NE(baseMangle, softPackagesChanged.mangleForCacheKey());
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

TEST(PackageInfoTest, ReturnsTheActiveExplicitDeploymentInPlace) {
  ActiveDeploymentConfig config;
  auto const info = deploymentPackageInfo("prod");

  EXPECT_EQ(info.getActiveDeployment(), &info.deployments().at("production"));
}

// Selected members only choose which files a build includes, so the active
// deployment of a family is its template whatever the selection.
TEST(PackageInfoTest, ReturnsTheActiveImplicitDeploymentTemplate) {
  ActiveDeploymentConfig config;
  Cfg::Eval::ActiveDeployment = "prototypes";
  Cfg::Eval::SelectImplicitPackage = {"alpha"};
  auto const info = implicitPackageInfo();

  EXPECT_EQ(
    info.getActiveDeployment(),
    &info.implicitDeployments().at("prototypes")
  );
}

// PACKAGES.toml rejects a deployment named after a family, but HHVM still
// loads a configuration that has errors.
TEST(PackageInfoTest, PrefersAnExplicitDeploymentNamedAfterAFamily) {
  ActiveDeploymentConfig config;
  Cfg::Eval::ActiveDeployment = "prototypes";
  auto info = implicitPackageInfo();
  info.m_deployments.emplace(
    "prototypes", PackageInfo::Deployment{{"prod"}, {}}
  );

  EXPECT_EQ(info.getActiveDeployment(), &info.deployments().at("prototypes"));
}

TEST(PackageInfoTest, IgnoresAnImplicitDeploymentTemplateWithoutItsFamily) {
  ActiveDeploymentConfig config;
  Cfg::Eval::ActiveDeployment = "prototypes";
  auto info = implicitPackageInfo();
  info.m_implicitPackageFamilies.clear();

  EXPECT_EQ(info.getActiveDeployment(), nullptr);
}

// Checks that an implicit package name resolves to its path prefix.
TEST(PackageInfoTest, ResolvesImplicitPackageNamesToPathPrefixes) {
  auto const info = implicitPackageInfo();
  EXPECT_EQ(
    info.implicitPackageNameToPathPrefix("prototypes.alpha"),
    std::optional<std::string>{"www/prototypes/alpha/"}
  );
}

// Checks that names without a declared implicit family do not resolve.
TEST(PackageInfoTest, RejectsUnknownImplicitPackageNamesToPathPrefixes) {
  auto const info = implicitPackageInfo();
  for (auto const name : {
         "prototypes",
         ".alpha",
         "prototypes.",
         "unknown.alpha",
       }) {
    EXPECT_FALSE(info.implicitPackageNameToPathPrefix(name).has_value()) << name;
  }
}

TEST(UnitEmitterAttributesTest, ResolvesPhysicalAndRepoRelativePaths) {
  folly::test::TemporaryDirectory temp{"unit-emitter-attributes"};
  auto const root = std::filesystem::path{temp.path().native()};
  std::filesystem::create_directories(root / "strict");
  std::filesystem::create_directories(root / "notice");
  std::filesystem::create_directories(root / "loose");

  std::ofstream config{root / ".hhvmconfig.hdf"};
  config << "Autoload {\n}\n";
  config.close();
  std::ofstream packages{root / "PACKAGES.toml"};
  packages << R"(
[packages]
[packages.strict]
include_paths = ["//strict/"]
enable_strict_isolation = true

[packages.notice]
include_paths = ["//notice/"]
enable_strict_isolation = true
raise_dynamic_class_load_error = false

[packages.loose]
include_paths = ["//loose/"]

[strict_isolation]
loader_paths = ["//loader/", "//loose/Loader.php", "//strict/loader/"]
)";
  packages.close();

  auto const& options = RepoOptions::forFile((root / "strict/C.php").c_str());
  auto const strict = UnitEmitterAttributes::forAbsolutePath(
    root / "loose/../strict/C.php", options
  );
  EXPECT_EQ(strict.strictPackage, makeStaticString("strict"));
  EXPECT_TRUE(strict.raiseDynamicClassLoadError);
  EXPECT_FALSE(strict.loader);

#ifndef NDEBUG
  EXPECT_DEATH(
    UnitEmitterAttributes::forAbsolutePath("strict/C.php", options), ""
  );
#endif

  auto const notice = UnitEmitterAttributes::forRepoRelativePath(
    "notice/C.php", options.flags()
  );
  EXPECT_EQ(notice.strictPackage, makeStaticString("notice"));
  EXPECT_FALSE(notice.raiseDynamicClassLoadError);

  auto const loose = UnitEmitterAttributes::forAbsolutePath(
    root / "strict/../loose/C.php", options
  );
  EXPECT_EQ(loose.strictPackage, nullptr);
  EXPECT_FALSE(loose.raiseDynamicClassLoadError);
  EXPECT_FALSE(loose.loader);

  auto const loader = UnitEmitterAttributes::forAbsolutePath(
    root / "loader/nested/C.php", options
  );
  EXPECT_EQ(loader.strictPackage, nullptr);
  EXPECT_TRUE(loader.loader);
  auto const isLoader = [&] (const char* path) {
    return UnitEmitterAttributes::forRepoRelativePath(
      path, options.flags()
    ).loader;
  };
  EXPECT_TRUE(isLoader("loose/Loader.php"));
  EXPECT_FALSE(isLoader("loose/Loader.php.bak"));

  // The parser drops loader paths that overlap a strict package.
  EXPECT_EQ(
    options.packageInfo().loaderPaths(),
    (std::vector<std::string>{"loader/", "loose/Loader.php"})
  );
}

TEST(UnitEmitterAttributesTest, ParticipatesInUnitCacheKey) {
  auto const& options = RepoOptions::defaults().flags();
  auto const defaults = UnitEmitterAttributes::defaults();
  auto const key = [&] (UnitEmitterAttributes attributes) {
    return mangleUnitSha1("source", "file.php", options, attributes);
  };
  auto const strict = UnitEmitterAttributes{makeStaticString("a"), false};

  EXPECT_NE(key(defaults), key(strict));
  EXPECT_NE(key(strict), key({makeStaticString("a"), true}));
  EXPECT_NE(key(strict), key({makeStaticString("b"), false}));
  EXPECT_NE(key(defaults), key({nullptr, false, true}));
}


} // namespace
} // namespace HPHP
