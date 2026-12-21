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

//////////////////////////////////////////////////////////////////////

#pragma once

#include "hphp/util/file.h"
#include "hphp/util/hash-set.h"

#include "hphp/runtime/base/type-string.h"

#include <array>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace HPHP { namespace FileUtil {

///////////////////////////////////////////////////////////////////////////////

/**
 * Make sure path exists. Same as "mkdir -p", but "a/b" will only make sure
 * "a/" exists, treating "b" as a file name.
 */
bool mkdir(const std::string &path, int mode = 0777);

/**
 * Make dest directory look identical to src by copying files and directories,
 * without copying identical files (so they keep the same timestamp as before).
 */
void syncdir(const std::string &dest, const std::string &src,
             bool keepSrc = false);

/**
 * Copy srcfile to dstfile, return 0 on success, -1 otherwise
 */
int copy(const char *srcfile, const char *dstfile);

/**
 * Like copy but using little disk-cache
 */
int directCopy(const char *srcfile, const char *dstfile);

/**
 * Like rename(2), but takes care of cross-filesystem rename.
 */
int rename(const char *oldname, const char *newname);

/**
 * Like rename but using little disk-cache
 */
int directRename(const char *oldname, const char *newname);

/**
 * Like system(3), but automatically print errors if execution fails.
 */
int ssystem(const char *command);

/**
 * Find the relative path from a directory with trailing slash to the file
 */
OptString relativePath(const std::string& fromDir, const OptString& toFile);

/**
 * Canonicalize path to remove "..", "." and "\/", etc..
 */
OptString canonicalize(const OptString& path);
OptString canonicalize(const std::string& path);
OptString canonicalize(const char* path, size_t len,
                       bool collapse_slashes = true);

std::string expandUser(const std::string& path,
                       const std::string& sysUser = "");
/**
 * Makes sure there is ending slash by changing "path/name" to "path/name/".
 */
std::string normalizeDir(const std::string &dirname);

/**
 * Thread-safe dirname().
 */
OptString dirname(const OptString& path);

/**
 * Search for PHP, JS, or other files under a directory.
 */
void find(std::vector<std::string> &out,
          const std::string &root, const std::string& path, bool php,
          bool failHard,
          const hphp_fast_string_set *excludeDirs = nullptr,
          const hphp_fast_string_set *excludeFiles = nullptr);

/**
 * Search for PHP or non-PHP files under a directory, calling callback for
 * each one found.
 */
template <typename F>
void find(std::vector<std::string> &out,
          const std::string &root, const std::string& path, bool php,
          const F& callback);

/**
 * Determines if a given string is a valid path or not
 * (ie: contains no null bytes)
 */
bool isValidPath(const OptString& path);

/**
 * Helper functions for use with FileUtil::isValidPath
 */
bool checkPathAndWarn(const OptString& path,
                      const char* func_name,
                      int param_pos);
void checkPathAndError(const OptString& path,
                       const char* func_name,
                       int param_pos);

/**
 * If any parent of the directory the script cmd was run from includes the
 * relative path suffix, and the file at that path is readable, then perform
 * action() on that file. Continues processing up the directory tree until
 * action() returns true.
 */
template <class Action>
bool runRelative(std::string suffix, OptString cmd,
                 const char* currentDir, Action action);

bool isSystemName(folly::StringPiece path);

/*
 * The extensions (without the '.') of the files which hold PHP or Hack
 * source, rather than static content.
 */
constexpr std::array<std::string_view, 4> kPHPSourceExtensions{
  "php", "hack", "hackpartial", "hh"
};

/*
 * Whether path has one of the kPHPSourceExtensions.
 */
bool isPHPSource(std::string_view path);

///////////////////////////////////////////////////////////////////////////////
}
}
