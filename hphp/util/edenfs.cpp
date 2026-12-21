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

#include "hphp/util/edenfs.h"

#include <stdexcept>

namespace HPHP::edenfs {

//////////////////////////////////////////////////////////////////////

OpenMountHook g_open_mount_hook{nullptr};

bool supported() {
  return g_open_mount_hook != nullptr;
}

std::string escapeGlob(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (auto const c : s) {
    if (c == '*' || c == '?' || c == '[' || c == '\\') out += '\\';
    out += c;
  }
  return out;
}

std::unique_ptr<Mount> openMount(const std::string& path) {
  if (!g_open_mount_hook) {
    throw std::logic_error{
      "This build has no EdenFS support (check edenfs::supported() first)"
    };
  }
  return g_open_mount_hook(path);
}

//////////////////////////////////////////////////////////////////////

}
