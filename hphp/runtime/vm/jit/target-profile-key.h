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

#include "hphp/runtime/vm/srckey.h"

namespace HPHP::jit {

constexpr Offset kTargetProfilePrologueOffset = -1;
constexpr Offset kTargetProfileFuncEntryOffset = -2;
constexpr Offset kTargetProfileNamedParamsFuncEntryOffset = -3;

inline bool isValidTargetProfileOffset(Offset offset) {
  return offset >= 0 || offset == kTargetProfilePrologueOffset ||
    offset == kTargetProfileFuncEntryOffset ||
    offset == kTargetProfileNamedParamsFuncEntryOffset;
}

inline Offset targetProfileOffset(SrcKey sk) {
  // These sites have no bytecode offset. Different argument counts are
  // distinguished by the profile translation ID in the RDS key.
  if (sk.prologue()) return kTargetProfilePrologueOffset;
  if (sk.namedParamsFuncEntry()) return kTargetProfileNamedParamsFuncEntryOffset;
  if (sk.funcEntry()) return kTargetProfileFuncEntryOffset;
  return sk.offset();
}

}
