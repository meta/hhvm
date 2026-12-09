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

#include "hphp/hack/src/packages/ffi_bridge/packages_ffi.rs.h"

#include <fmt/format.h>

#include <stdexcept>
#include <system_error>

namespace HPHP {

std::optional<PackageInfo::Deployment> resolveActiveDeployment(
  const PackageInfo& packageInfo,
  std::string_view name,
  const std::vector<std::string>& selectedImplicitPackages
) {
  if (name.empty()) return std::nullopt;

  auto const& deployments = packageInfo.deployments();
  auto const explicitDeployment = deployments.find(std::string{name});
  if (explicitDeployment != deployments.end()) {
    if (!selectedImplicitPackages.empty()) {
      throw std::runtime_error(
        "Eval.SelectImplicitPackage requires an active implicit deployment; "
        "Eval.ActiveDeployment is set to '" + std::string{name} + "'"
      );
    }
    return explicitDeployment->second;
  }

  auto const implicitDeployment = packageInfo.findImplicitDeployment(name);
  if (!implicitDeployment) return std::nullopt;

  auto deployment = *implicitDeployment;
  if (selectedImplicitPackages.empty()) {
    deployment.m_packages.emplace(name);
    return deployment;
  }

  for (auto const& member : selectedImplicitPackages) {
    if (!package::is_valid_package_name_segment(member)) return std::nullopt;
    deployment.m_packages.emplace(fmt::format("{}.{}", name, member));
  }
  return deployment;
}

std::optional<std::string> checkDeploymentSelection(
  const PackageInfo& packageInfo,
  std::string_view deployment,
  const std::vector<std::string>& selectedImplicitPackages,
  const std::filesystem::path& packageRoot
) {
  if (selectedImplicitPackages.empty()) return std::nullopt;

  if (packageInfo.deployments().contains(std::string{deployment}) ||
      !packageInfo.findImplicitDeployment(deployment)) {
    return fmt::format(
      "Eval.SelectImplicitPackage requires Eval.ActiveDeployment to name an "
      "[implicit_deployments] entry; Eval.ActiveDeployment is set to '{}'",
      deployment
    );
  }

  for (auto const& member : selectedImplicitPackages) {
    if (!package::is_valid_package_name_segment(member)) {
      return fmt::format(
        "Eval.SelectImplicitPackage entry '{}' is not a valid implicit "
        "package member name",
        member
      );
    }

    auto const package = fmt::format("{}.{}", deployment, member);
    auto const path = packageInfo.implicitPackageNameToPathPrefix(package);
    if (!path) {
      return fmt::format("Selected implicit package {} has no path", package);
    }
    std::error_code error;
    if (!std::filesystem::is_directory(packageRoot / *path, error)) {
      return fmt::format(
        "Selected implicit package {} has no directory {} under {}",
        package,
        *path,
        packageRoot.string()
      );
    }
  }
  return std::nullopt;
}

}
