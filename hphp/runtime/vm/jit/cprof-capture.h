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

#include <array>
#include <cstddef>
#include <optional>
#include <vector>

#include "hphp/runtime/vm/jit/cprof-record.h"
#include "hphp/runtime/vm/jit/types.h"

namespace HPHP {
struct Func;
}

namespace HPHP::jit {

struct ProfData;

}

namespace HPHP::jit::cprof {

enum class ContProfCaptureRejection {
  InvalidFuncKey,
  NoProfileTranslations,
  PrologueOrResumedTranslation,
  UnexpectedRegion,
  UnexpectedBlock,
  InvalidEntry,
  InvalidLocalTypeGuards,
  InvalidStackTypeGuards,
  InvalidEntryTypeGuards,
  InvalidLocalPostconditions,
  InvalidStackPostconditions,
  ZeroExecutionCount,
  NoEligibleCandidates,
  InvalidFinalRecord,
  Count,
};

enum class ContProfStackPostconditionRejection {
  NonpositiveOffset,
  PastMaxStackCells,
  BottomType,
  NonCellType,
  Count,
};

/*
 * Per-snapshot counts, reset on each call. InvalidFuncKey,
 * NoProfileTranslations, NoEligibleCandidates, and InvalidFinalRecord count
 * terminal function failures. Other reasons count the first rejection of each
 * examined translation, including when the function snapshot succeeds.
 * InvalidEntry also covers malformed bytecode starts.
 * All eligible translations are retained. Additional variants count retained
 * translations beyond the first at each start, before final record validation.
 * Nonzero-stack translations are a subset of retained translations.
 * Omitted stack slots count cleared temporary callee inputs outside the
 * caller's bound, only in eligible translations, before final record validation.
 * Stack-postcondition details partition InvalidStackPostconditions. The
 * no-candidates flag means at least one stack postcondition was rejected and
 * no translation survived admission. The
 * no-continuations flag means a positive-count Bytecode start was rejected
 * here and no Bytecode candidate survived. Neither implies a final-record
 * outcome; both are per-snapshot observations, not unique function counts.
 * Region/block details partition UnexpectedRegion/UnexpectedBlock, using the
 * first failing condition. Missing regions include null and zero-block regions.
 * Caller source counts precede physical-call deduplication; filters and retained
 * sites follow it. Deserialized caller occurrences have no physical address.
 * Caller edges count unique caller keys, before final record validation.
 */
struct ContProfCaptureStats {
  size_t translationsExamined{};
  size_t translationsEligible{};
  size_t translationsRetained{};
  size_t translationsAdditionalVariantsRetained{};
  size_t translationsNonzeroStack{};
  size_t stackPostconditionOmittedSlots{};
  size_t translationsWithOmittedStackPostconditions{};
  size_t missingRegions{};
  size_t multipleBlockRegions{};
  size_t mismatchedBlockStarts{};
  size_t invalidStackOffsets{};
  size_t emptyBlocks{};
  size_t prologueCallerSites{};
  size_t entryCallerSites{};
  size_t duplicateCallerSites{};
  size_t unmappedCallers{};
  size_t nonProfileCallers{};
  size_t invalidCallers{};
  size_t zeroCountCallers{};
  size_t retainedCallerSites{};
  size_t callerEdges{};
  bool stackPostconditionNoCandidates{};
  bool stackPostconditionNoContinuations{};
  std::array<
    size_t, static_cast<size_t>(ContProfStackPostconditionRejection::Count)
  > stackPostconditionRejections{};
  std::array<size_t, static_cast<size_t>(ContProfCaptureRejection::Count)>
    rejections{};
};

/*
 * Snapshot all representable, positive-count translations for `func`,
 * retaining every variant at each start. Returns nullopt if no valid
 * portable record can be produced. If non-null, `sourceTransIds` receives the
 * original TransID for each retained translation; `prologueSourceTransIds`
 * similarly receives one ID for each captured prologue bucket.
 */
std::optional<ContProfProfileRecord>
snapshotContProfProfileRecord(
  const ProfData&,
  const Func&,
  std::vector<TransID>* sourceTransIds = nullptr,
  ContProfCaptureStats* stats = nullptr,
  std::vector<TransID>* prologueSourceTransIds = nullptr
);

}
