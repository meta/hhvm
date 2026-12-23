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

#include "hphp/runtime/vm/jit/cprof-controller.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <folly/Synchronized.h>

#include "hphp/runtime/base/rds-symbol.h"
#include "hphp/runtime/base/rds.h"
#include "hphp/runtime/base/unit-cache.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/jit/cprof-capture.h"
#include "hphp/runtime/vm/jit/cprof-checkpoint.h"
#include "hphp/runtime/vm/jit/cprof-counter.h"
#include "hphp/runtime/vm/jit/cprof-key.h"
#include "hphp/runtime/vm/jit/cprof-target-profile.h"
#include "hphp/runtime/vm/jit/target-profile-key.h"
#include "hphp/runtime/vm/unit.h"
#include "hphp/util/assertions.h"
#include "hphp/util/configs/jit.h"
#include "hphp/util/configs/repo.h"
#include "hphp/util/hash-map.h"
#include "hphp/util/service-data.h"

namespace HPHP::jit::cprof {

namespace {

// Cumulative process totals. Opportunities are sync/async profile optimizations
// with capture configured, including those skipped because the writer is not
// active. Disabled capture does not touch any counters.
auto const s_captureOpportunities = ContProfCounter(
  "jit.cprof.capture.opportunities"
);
// The async-only subset, counted after the queued optimization is accepted,
// not when it is enqueued (enqueueing can deduplicate or reject requests).
auto const s_asyncCaptureOpportunities = ContProfCounter(
  "jit.cprof.capture.async_opportunities"
);
auto const s_captureSkippedInactive = ContProfCounter(
  "jit.cprof.capture.skipped_inactive"
);
// Attempts count calls to captureContProfProfile. Snapshot outcomes precede
// duplicate detection, so successes = stored_records + replaced_records +
// duplicates. Retaining imported originals does not count as a fresh capture.
auto const s_captureAttempts = ContProfCounter(
  "jit.cprof.capture.attempts"
);
auto const s_snapshotSuccesses = ContProfCounter(
  "jit.cprof.capture.snapshot_successes"
);
auto const s_snapshotFailures = ContProfCounter(
  "jit.cprof.capture.snapshot_failures"
);
auto const s_storedRecords = ContProfCounter(
  "jit.cprof.capture.stored_records"
);
// Successful fresh captures replacing a retained original, once per key.
auto const s_replacedRecords = ContProfCounter(
  "jit.cprof.capture.replaced_records"
);
// Compatible replay records newly retained for subsequent checkpoints.
auto const s_retainedRecords = ContProfCounter(
  "jit.cprof.startup.retained_records"
);
auto const s_duplicates = ContProfCounter(
  "jit.cprof.capture.duplicates"
);
// Translation totals include successful snapshots discarded as duplicate
// functions. Retained translations precede final record validation.
auto const s_translationsExamined = ContProfCounter(
  "jit.cprof.capture.translations_examined"
);
auto const s_translationsEligible = ContProfCounter(
  "jit.cprof.capture.translations_eligible"
);
auto const s_translationsRetained = ContProfCounter(
  "jit.cprof.capture.translations_retained"
);
auto const s_translationsAdditionalVariantsRetained = ContProfCounter(
  "jit.cprof.capture.translations_additional_variants_retained"
);
auto const s_translationsNonzeroStack = ContProfCounter(
  "jit.cprof.capture.translations_nonzero_stack"
);
// First-failing detail subsets of unexpected_region and unexpected_block.
auto const s_missingRegions = ContProfCounter(
  "jit.cprof.capture.rejected.missing_region"
);
auto const s_multipleBlockRegions = ContProfCounter(
  "jit.cprof.capture.rejected.multiple_blocks"
);
auto const s_mismatchedBlockStarts = ContProfCounter(
  "jit.cprof.capture.rejected.mismatched_block_start"
);
auto const s_invalidStackOffsets = ContProfCounter(
  "jit.cprof.capture.rejected.invalid_stack_offset"
);
auto const s_emptyBlocks = ContProfCounter(
  "jit.cprof.capture.rejected.empty_block"
);
// First-failure reasons partition rejected.invalid_stack_postconditions.
ContProfCounter const s_stackPostconditionRejections[] = {
  ContProfCounter("jit.cprof.capture.stack_postconditions.nonpositive_offset"),
  ContProfCounter("jit.cprof.capture.stack_postconditions.past_max_stack_cells"),
  ContProfCounter("jit.cprof.capture.stack_postconditions.bottom_type"),
  ContProfCounter("jit.cprof.capture.stack_postconditions.non_cell_type"),
};
static_assert(std::size(s_stackPostconditionRejections) ==
              static_cast<size_t>(ContProfStackPostconditionRejection::Count));
// Function snapshot attempts, including duplicates and zero-count rejections.
auto const s_stackPostconditionFunctions = ContProfCounter(
  "jit.cprof.capture.stack_postconditions.functions"
);
auto const s_stackPostconditionNoCandidates = ContProfCounter(
  "jit.cprof.capture.stack_postconditions.no_candidates"
);
auto const s_stackPostconditionNoContinuations = ContProfCounter(
  "jit.cprof.capture.stack_postconditions.no_continuations"
);
// Eligible translations only, before per-start dedup and final validation.
auto const s_stackPostconditionOmittedSlots = ContProfCounter(
  "jit.cprof.capture.stack_postconditions.omitted_slots"
);
auto const s_translationsWithOmittedStackPostconditions = ContProfCounter(
  "jit.cprof.capture.stack_postconditions.translations_with_omissions"
);
// Caller observations include snapshots later discarded as duplicate records.
auto const s_prologueCallerSites = ContProfCounter(
  "jit.cprof.capture.callers.prologue_sites"
);
auto const s_entryCallerSites = ContProfCounter(
  "jit.cprof.capture.callers.entry_sites"
);
auto const s_duplicateCallerSites = ContProfCounter(
  "jit.cprof.capture.callers.duplicate_sites"
);
auto const s_unmappedCallers = ContProfCounter(
  "jit.cprof.capture.callers.unmapped"
);
auto const s_nonProfileCallers = ContProfCounter(
  "jit.cprof.capture.callers.non_profile"
);
auto const s_invalidCallers = ContProfCounter(
  "jit.cprof.capture.callers.invalid"
);
auto const s_zeroCountCallers = ContProfCounter(
  "jit.cprof.capture.callers.zero_count"
);
auto const s_retainedCallerSites = ContProfCounter(
  "jit.cprof.capture.callers.retained_sites"
);
auto const s_callerEdges = ContProfCounter(
  "jit.cprof.capture.callers.edges"
);
// Current process-local record count, updated under the record-map lock.
auto const s_recordsCount = ContProfCounter(
  "jit.cprof.capture.records"
);
// Sites outside the function or the translation's synthetic entry, rejected
// before snapshot attempts.
auto const s_targetProfilesOutOfBounds = ContProfCounter(
  "jit.cprof.target.capture.out_of_bounds"
);

// Rejection scopes and first-rejection semantics are defined by
// ContProfCaptureStats. Flush at most once per nonzero reason per function.
struct RejectionCounter {
  ContProfCaptureRejection reason;
  ContProfCounter counter;
};
using Rejection = ContProfCaptureRejection;
RejectionCounter const s_rejections[] = {
  {Rejection::InvalidFuncKey, ContProfCounter(
    "jit.cprof.capture.rejected.invalid_func_key")},
  {Rejection::NoProfileTranslations, ContProfCounter(
    "jit.cprof.capture.rejected.no_profile_translations")},
  {Rejection::PrologueOrResumedTranslation, ContProfCounter(
    "jit.cprof.capture.rejected.prologue_or_resumed_translation")},
  {Rejection::UnexpectedRegion, ContProfCounter(
    "jit.cprof.capture.rejected.unexpected_region")},
  {Rejection::UnexpectedBlock, ContProfCounter(
    "jit.cprof.capture.rejected.unexpected_block")},
  {Rejection::InvalidEntry, ContProfCounter(
    "jit.cprof.capture.rejected.invalid_entry")},
  {Rejection::InvalidLocalTypeGuards, ContProfCounter(
    "jit.cprof.capture.rejected.invalid_local_type_guards")},
  {Rejection::InvalidStackTypeGuards, ContProfCounter(
    "jit.cprof.capture.rejected.invalid_stack_type_guards")},
  {Rejection::InvalidEntryTypeGuards, ContProfCounter(
    "jit.cprof.capture.rejected.invalid_entry_type_guards")},
  {Rejection::InvalidLocalPostconditions, ContProfCounter(
    "jit.cprof.capture.rejected.invalid_local_postconditions")},
  {Rejection::InvalidStackPostconditions, ContProfCounter(
    "jit.cprof.capture.rejected.invalid_stack_postconditions")},
  {Rejection::ZeroExecutionCount, ContProfCounter(
    "jit.cprof.capture.rejected.zero_execution_count")},
  {Rejection::NoEligibleCandidates, ContProfCounter(
    "jit.cprof.capture.rejected.no_eligible_candidates")},
  {Rejection::InvalidFinalRecord, ContProfCounter(
    "jit.cprof.capture.rejected.invalid_final_record")},
};

/*
 * A captured record plus what the target-profile sweep needs later.
 * Source IDs are cleared once the sweep has run. `bytecodeLength` is kept so
 * the sweep does not need the Func.
 */
struct CapturedRecord {
  ContProfProfileRecord record;
  std::vector<TransID> sourceTransIds;
  Offset bytecodeLength{0};
  bool retained{false};
  std::vector<TransID> sourcePrologueTransIds;

  bool hasPendingTargetProfiles() const {
    return !sourceTransIds.empty() || !sourcePrologueTransIds.empty();
  }
};

struct TargetProfileDestination {
  std::vector<ContProfTargetProfile>* profiles;
  // Absent for a prologue, whose only permitted site is -1.
  std::optional<ContProfStartKind> start;
  Offset bytecodeLength;
};

using RecordMap = std::map<ContProfFuncKey, CapturedRecord>;
folly::Synchronized<RecordMap> s_records;

void snapshotTargetProfiles(std::vector<CapturedRecord>& records) {
  size_t numPendingTranslations = 0;
  for (auto const& captured : records) {
    numPendingTranslations += captured.sourceTransIds.size();
    numPendingTranslations += captured.sourcePrologueTransIds.size();
  }

  hphp_fast_map<TransID, TargetProfileDestination> destinations;
  destinations.reserve(numPendingTranslations);

  for (auto& captured : records) {
    if (!captured.hasPendingTargetProfiles()) continue;

    assertx(
      captured.sourceTransIds.size() == captured.record.translations.size()
    );
    assertx(
      captured.sourcePrologueTransIds.size() == captured.record.prologues.size()
    );

    for (size_t i = 0; i < captured.sourceTransIds.size(); ++i) {
      auto& translation = captured.record.translations[i];
      translation.targetProfiles.clear();
      auto const DEBUG_ONLY inserted = destinations.emplace(
        captured.sourceTransIds[i],
        TargetProfileDestination{
          &translation.targetProfiles, translation.startKind,
          captured.bytecodeLength
        }
      ).second;
      assertx(inserted);
    }
    for (size_t i = 0; i < captured.sourcePrologueTransIds.size(); ++i) {
      auto& prologue = captured.record.prologues[i];
      prologue.targetProfiles.clear();
      auto const DEBUG_ONLY inserted = destinations.emplace(
        captured.sourcePrologueTransIds[i],
        TargetProfileDestination{&prologue.targetProfiles, std::nullopt, 0}
      ).second;
      assertx(inserted);
    }
  }

  if (destinations.empty()) return;

  size_t outOfBounds = 0;
  rds::visitSymbols([&](
      const rds::Symbol& symbol,
      rds::Handle handle,
      uint32_t allocationSize) {
    auto const profile = std::get_if<rds::Profile>(&symbol);
    if (!profile) return;

    auto const it = destinations.find(profile->transId);
    if (it == destinations.end()) return;

    auto const& destination = it->second;
    auto const validSite = destination.start
      ? profile->bcOff < destination.bytecodeLength &&
        isValidContProfTargetProfileSite(*destination.start, profile->bcOff)
      : profile->bcOff == kTargetProfilePrologueOffset;
    if (!validSite) {
      ++outOfBounds;
      return;
    }

    auto snapshot = snapshotContProfTargetProfile(
      *profile,
      handle,
      allocationSize
    );
    if (!snapshot) return;

    destination.profiles->push_back(std::move(*snapshot));
  });
  if (outOfBounds) s_targetProfilesOutOfBounds->addValue(outOfBounds);

  for (auto& captured : records) {
    if (!captured.hasPendingTargetProfiles()) continue;

    for (auto& translation : captured.record.translations) {
      std::sort(
        translation.targetProfiles.begin(),
        translation.targetProfiles.end(),
        contProfTargetProfileKeyLess
      );
    }
    for (auto& prologue : captured.record.prologues) {
      std::sort(
        prologue.targetProfiles.begin(), prologue.targetProfiles.end(),
        contProfTargetProfileKeyLess
      );
    }

    // Capture produces valid payloads, and RDS profile keys are
    // unique, so sorting must leave the record valid.
    assertx(isValidContProfProfileRecord(captured.record));
  }
}

}

std::vector<std::string> snapshotContProfLoadedUnits() {
  if (!Cfg::Repo::Authoritative) return {};
  auto const units = loadedUnitsRepoAuth();
  std::vector<std::string> paths;
  paths.reserve(units.size());
  for (auto const unit : units) {
    if (unit->isSystemLib()) continue;
    if (auto path = contProfUnitPath(*unit)) {
      paths.push_back(std::move(*path));
    }
  }
  return paths;
}

void maybeCaptureContProfProfile(
  const ProfData& profData,
  const Func& func,
  uint64_t requestsBeforeOptimize,
  bool async
) {
  if (!Cfg::Jit::ContProfCaptureEnabled) return;
  s_captureOpportunities->increment();
  if (async) s_asyncCaptureOpportunities->increment();
  if (!contProfActive()) {
    s_captureSkippedInactive->increment();
    return;
  }
  captureContProfProfile(profData, func, requestsBeforeOptimize);
}

bool captureContProfProfile(
  const ProfData& profData,
  const Func& func,
  uint64_t requestsBeforeOptimize
) {
  s_captureAttempts->increment();
  ContProfCaptureStats stats;
  std::vector<TransID> sourceTransIds;
  std::vector<TransID> sourcePrologueTransIds;
  auto record = snapshotContProfProfileRecord(
    profData, func, &sourceTransIds, &stats, &sourcePrologueTransIds
  );
  auto const addCount = [](const ContProfCounter& counter, size_t count) {
    if (count) counter->addValue(count);
  };
  addCount(s_translationsExamined, stats.translationsExamined);
  addCount(s_translationsEligible, stats.translationsEligible);
  addCount(s_translationsRetained, stats.translationsRetained);
  addCount(
    s_translationsAdditionalVariantsRetained,
    stats.translationsAdditionalVariantsRetained
  );
  addCount(s_translationsNonzeroStack, stats.translationsNonzeroStack);
  addCount(s_missingRegions, stats.missingRegions);
  addCount(s_multipleBlockRegions, stats.multipleBlockRegions);
  addCount(s_mismatchedBlockStarts, stats.mismatchedBlockStarts);
  addCount(s_invalidStackOffsets, stats.invalidStackOffsets);
  addCount(s_emptyBlocks, stats.emptyBlocks);
  if (stats.rejections[static_cast<size_t>(
        ContProfCaptureRejection::InvalidStackPostconditions
      )]) {
    s_stackPostconditionFunctions->increment();
  }
  addCount(s_stackPostconditionNoCandidates, stats.stackPostconditionNoCandidates);
  addCount(s_stackPostconditionNoContinuations,
           stats.stackPostconditionNoContinuations);
  addCount(s_stackPostconditionOmittedSlots, stats.stackPostconditionOmittedSlots);
  addCount(s_translationsWithOmittedStackPostconditions,
           stats.translationsWithOmittedStackPostconditions);
  for (size_t i = 0; i < stats.stackPostconditionRejections.size(); ++i) {
    addCount(s_stackPostconditionRejections[i],
             stats.stackPostconditionRejections[i]);
  }
  addCount(s_prologueCallerSites, stats.prologueCallerSites);
  addCount(s_entryCallerSites, stats.entryCallerSites);
  addCount(s_duplicateCallerSites, stats.duplicateCallerSites);
  addCount(s_unmappedCallers, stats.unmappedCallers);
  addCount(s_nonProfileCallers, stats.nonProfileCallers);
  addCount(s_invalidCallers, stats.invalidCallers);
  addCount(s_zeroCountCallers, stats.zeroCountCallers);
  addCount(s_retainedCallerSites, stats.retainedCallerSites);
  addCount(s_callerEdges, stats.callerEdges);
  for (auto const& rejection : s_rejections) {
    auto const count = stats.rejections[static_cast<size_t>(rejection.reason)];
    addCount(rejection.counter, count);
  }
  if (!record) {
    s_snapshotFailures->increment();
    return false;
  }
  s_snapshotSuccesses->increment();

  record->header.requestsBeforeOptimize = requestsBeforeOptimize;
  auto key = record->header.funcKey;
  CapturedRecord captured{
    std::move(*record), std::move(sourceTransIds), func.bclen(), false,
    std::move(sourcePrologueTransIds)
  };
  auto records = s_records.wlock();
  auto const [it, inserted] = records->try_emplace(
    std::move(key), std::move(captured)
  );
  if (!inserted) {
    if (!it->second.retained) {
      s_duplicates->increment();
      return false;
    }
    it->second = std::move(captured);
  }
  (inserted ? s_storedRecords : s_replacedRecords)->increment();
  s_recordsCount->setValue(records->size());
  return true;
}

bool retainContProfProfileRecord(const ContProfProfileRecord& record) {
  assertx(isValidContProfProfileRecord(record));
  auto records = s_records.wlock();
  if (!records->try_emplace(
    record.header.funcKey, CapturedRecord{record, {}, 0, true}
  ).second) {
    return false;
  }
  s_retainedRecords->increment();
  s_recordsCount->setValue(records->size());
  return true;
}

size_t numContProfProfileRecords() {
  auto records = s_records.rlock();
  return records->size();
}

std::vector<ContProfProfileRecord> snapshotContProfProfileRecords() {
  std::vector<CapturedRecord> capturedRecords;
  {
    auto records = s_records.rlock();
    capturedRecords.reserve(records->size());

    for (auto const& [_, captured] : *records) {
      capturedRecords.push_back(captured);
    }
  }

  snapshotTargetProfiles(capturedRecords);

  {
    auto records = s_records.wlock();

    for (auto& captured : capturedRecords) {
      if (!captured.hasPendingTargetProfiles()) continue;

      // Only retained originals can be replaced; pending sweeps belong to
      // fresh captures. Another snapshot may have finalized this capture.
      auto& stored = records->at(captured.record.header.funcKey);
      if (!stored.hasPendingTargetProfiles()) {
        captured.record = stored.record;
        continue;
      }

      stored.record = captured.record;
      stored.sourceTransIds = {};
      stored.sourcePrologueTransIds = {};
    }
  }

  std::vector<ContProfProfileRecord> result;
  result.reserve(capturedRecords.size());

  for (auto& captured : capturedRecords) {
    result.push_back(std::move(captured.record));
  }

  return result;
}

}
