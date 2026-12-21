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

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace HPHP::edenfs {

//////////////////////////////////////////////////////////////////////

/*
 * An EdenFS mount, queried through EdenFS's Thrift API rather than the
 * filesystem. All methods are thread-safe and throw on errors talking
 * to EdenFS.
 */
struct Mount {
  virtual ~Mount() = default;

  // Canonical absolute path of the mount root, without a trailing
  // slash.
  virtual const std::string& root() const = 0;

  struct GlobEntry {
    // Relative to the mount root.
    std::string m_path;
    bool m_symlink;
  };

  // All files and symlinks in the working copy (tracked, untracked and
  // ignored) matching any of the globs in requests, which are relative
  // to the mount root. Hidden paths (starting with a leading '.') are
  // skipped, and symlinks to directories are not followed. The order is
  // unspecified. Each element of requests is sent to EdenFS as a request
  // of its own, with up to maxInFlight of them in flight at once. EdenFS
  // runs each glob request on one thread, so splitting a large glob lets
  // it use several.
  virtual std::vector<GlobEntry> glob(
    const std::vector<std::vector<std::string>>& requests,
    size_t maxInFlight = 1
  ) = 0;

  // Names of the sub-directories (not symlinks to directories) of dir,
  // which is relative to the mount root, skipping ones starting with
  // '.'.
  virtual std::vector<std::string> listDirectories(const std::string& dir) = 0;
};

// Whether this build has EdenFS support (an implementation is linked in).
bool supported();

// Escape the characters EdenFS globs treat specially, so s matches
// literally in a glob pattern.
std::string escapeGlob(std::string_view s);

// Return the EdenFS mount containing path, or nullptr if path isn't in
// an EdenFS mount or the mount can't be used, in which case the caller
// should fall back to the filesystem. Throws if this build has no EdenFS
// support, so check supported() first.
std::unique_ptr<Mount> openMount(const std::string& path);

// Installed by the EdenFS implementation, if one is linked in.
using OpenMountHook = std::unique_ptr<Mount>(*)(const std::string&);
extern OpenMountHook g_open_mount_hook;

//////////////////////////////////////////////////////////////////////

}
