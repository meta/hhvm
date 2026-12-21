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

#include "hphp/runtime/vm/jit/code-cache.h"
#include "hphp/runtime/vm/jit/types.h"

namespace HPHP::jit {

struct Abi;
struct AsmInfo;
struct CGMeta;
struct IRUnit;
struct Vtext;
struct Vunit;

///////////////////////////////////////////////////////////////////////////////

/*
 * Information about the expected cost of inlining a function  call.
 */
struct Vcost {
  // The "cost" of inlining the callee is based on an estimate of the resulting
  // increase in code size
  int cost;
  // If the callee region contains bindjmp or fallback instructions track that
  // separately as executing them will be disproportionately expensive
  bool incomplete;
};

/*
 * Optimize, lower for the specified architecture, register allocate (if
 * desired), and perform more optimizations on the given unit.
 */
void optimize(Vunit&, const Abi&, bool regalloc);

/*
 * Emit code for the given unit using the given code areas. The unit must have
 * already been through the optimize() function. The caller must sync the
 * completed code ranges before execution, or relocate them first.
 */
void emit(Vunit&, Vtext&, CGMeta&, AsmInfo*);

/*
 * Emit code for the given Vunit, which must already be register-allocated, to
 * the given CodeBlocks.
 */
void emitVunit(Vunit& vunit, const IRUnit* unit,
               CodeCache::View code, CGMeta& fixups,
               Annotations* annotations = nullptr);

/*
 * Estimate the cost of a Vunit.
 */
Vcost computeVunitCost(const Vunit& unit);

///////////////////////////////////////////////////////////////////////////////
}
