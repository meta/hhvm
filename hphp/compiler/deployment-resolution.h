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

#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "hphp/runtime/base/package.h"

namespace HPHP {

/*
 * Build-time deployment resolution. Eval.SelectImplicitPackage only chooses
 * which members of an implicit package family hphp builds into a repo; the
 * runtime answers deployment queries from PackageInfo::getActiveDeployment(),
 * which ignores the selection.
 */

/*
 * The packages deployed by the deployment `name` with the implicit package
 * members `selectedImplicitPackages`: an explicit deployment as declared, or
 * an implicit deployment's template plus the selected members, or the whole
 * family when none are selected. Returns nullopt when `name` deploys nothing.
 * Throws when an explicit deployment is given selected members, which
 * checkDeploymentSelection reports first.
 */
std::optional<PackageInfo::Deployment> resolveActiveDeployment(
  const PackageInfo& packageInfo,
  std::string_view name,
  const std::vector<std::string>& selectedImplicitPackages
);

/*
 * Returns a user-facing error when `selectedImplicitPackages` cannot be
 * applied to `deployment`: the deployment is not an implicit deployment, a
 * member name is invalid, or a member has no directory under `packageRoot`.
 */
std::optional<std::string> checkDeploymentSelection(
  const PackageInfo& packageInfo,
  std::string_view deployment,
  const std::vector<std::string>& selectedImplicitPackages,
  const std::filesystem::path& packageRoot
);

}
