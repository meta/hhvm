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

namespace HPHP {

///////////////////////////////////////////////////////////////////////////////

/*
 * Given an object pointer `base' and an internal pointer `internal' for
 * `base', get the name of the data member referred to by `internal'.
 *
 * This is currently not used (its only caller, perf-mem-event logging, is
 * disabled), so it always returns nullptr. To implement it, walk T's data
 * members with C++26 reflection (std::meta::nonstatic_data_members_of) or,
 * until that is available, clang's __builtin_dump_struct, and return the
 * member whose bytes contain `internal'.
 */
template <typename T>
const char* nameof_member(const T* /*base*/, const void* /*internal*/) {
  return nullptr;
}

///////////////////////////////////////////////////////////////////////////////

}
