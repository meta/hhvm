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
#include <string>

namespace HPHP {

struct RepoOptions;
struct RepoOptionsFlags;
struct StringData;

struct UnitEmitterAttributes {
  // The static name of the file's strict package; null when it's in none.
  const StringData* strictPackage{nullptr};
  bool raiseDynamicClassLoadError : 1 {false};
  // The file is under a [strict_isolation] loader path.
  bool loader : 1 {false};

  static UnitEmitterAttributes defaults();
  static UnitEmitterAttributes forAbsolutePath(
    const std::filesystem::path&,
    const RepoOptions&
  );
  static UnitEmitterAttributes forRepoRelativePath(
    const std::filesystem::path&,
    const RepoOptionsFlags&
  );
  std::string mangle() const;

  bool operator==(const UnitEmitterAttributes&) const = default;
};

}
