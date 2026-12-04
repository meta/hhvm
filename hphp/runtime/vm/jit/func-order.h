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

#include <cstddef>
#include <cstdint>
#include <vector>

#include "hphp/runtime/base/types.h"
#include "hphp/runtime/vm/act-rec.h"
#include "hphp/runtime/vm/jit/prof-data-serialize.h"
#include "hphp/runtime/vm/jit/trans-rec.h"

namespace HPHP { namespace jit {

struct ProfData;

namespace FuncOrder {

struct FunctionProfile {
  uint32_t size{1};
  uint32_t samples{0};

  bool operator==(const FunctionProfile&) const = default;
};

struct CallEdge {
  size_t caller;
  size_t callee;
  uint64_t count;
};

struct OrderResult {
  std::vector<size_t> order;
  uint64_t baseProfCount{0};
  std::vector<uint32_t> targetCounts;
};

/*
 * Function indices identify nodes in edges, the returned order and targetCounts.
 * Samples are a lower bound, raised to the total incoming call count if needed.
 * Edge indices must be valid and sizes/counts must fit HFSort's existing limits.
 * No live Funcs are required, and the cached native order/counts are not changed.
 */
OrderResult compute(const std::vector<FunctionProfile>&,
                    const std::vector<CallEdge>&);

/*
 * Sum profiling body sizes and nontrivial entry counts, with native profiling's
 * minimum size/count estimates. The caller must keep pd and func alive.
 */
FunctionProfile profileFunction(const ProfData& pd, const Func* func);

/*
 * Compute the ordering for optimized functions using hfsort on the call graph.
 * Also returns the average profile count across functions in the graph.
 */
uint64_t compute();

/*
 * Get the cached function order.
 */
const std::vector<FuncId>& get();

/*
 * Get the cached function to callsite counts.
 */
const jit::hash_map<FuncId, uint32_t>& getTargetCounts();

/*
 * Serialize/deserialize the cached function order.
 */
void serialize(ProfDataSerializer&);
void deserialize(ProfDataDeserializer&);

/*
 * Set/get/clear the function associated with the given call-return address.
 */
void   setCallFuncId(TCA callRetAddr, FuncId funcId);
FuncId getCallFuncId(TCA callRetAddr);
void   clearCallFuncId(TCA callRetAddr);

/*
 * Increment the count for the top-most call in the stack at `callee' and its `fp'.
 */
void incCount(const Func* callee, const ActRec* fp);

/*
 * Record that a translation is emitted so that the size of functions can be
 * calculated.
 */
void recordTranslation(const TransRec& transRec);

} } }
