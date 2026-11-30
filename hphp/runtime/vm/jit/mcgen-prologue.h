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

#include "hphp/runtime/vm/jit/types.h"

namespace HPHP {

struct Func;
struct SrcKey;

namespace jit {

namespace tc {

struct FuncMetaInfo;

}

namespace mcgen {

/*
 * Regenerate all prologues of func that were previously generated.  The
 * prologues are sorted in ascending order of profile counters.
 * deferPublication keeps the generated prologues in FuncMetaInfo for publishing
 * after parallel generation finishes.
 */
void regeneratePrologues(Func* func, tc::FuncMetaInfo&, bool deferPublication);

}}}

