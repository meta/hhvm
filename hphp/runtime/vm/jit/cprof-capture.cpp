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

#include "hphp/runtime/vm/jit/cprof-capture.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include "hphp/runtime/vm/class.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/jit/func-order.h"
#include "hphp/runtime/vm/jit/guard-constraint.h"
#include "hphp/runtime/vm/jit/prof-data.h"
#include "hphp/runtime/vm/jit/region-selection.h"
#include "hphp/runtime/vm/jit/srcdb.h"
#include "hphp/runtime/vm/jit/tc.h"
#include "hphp/runtime/vm/jit/trans-cfg.h"
#include "hphp/runtime/vm/preclass-emitter.h"
#include "hphp/runtime/vm/preclass.h"
#include "hphp/util/assertions.h"
#include "hphp/util/configs/repo.h"
#include "hphp/util/hash-map.h"
#include "hphp/util/hash-set.h"
#include "hphp/util/logger.h"
#include "hphp/util/trace.h"

namespace HPHP::jit::cprof {

TRACE_SET_MOD(cprof)

namespace {

std::shared_ptr<const ContProfClassGuard> snapshotClassGuard(
  Type type,
  DataTypeCategory category
) {
  if (!Cfg::Repo::Authoritative || category != DataTypeSpecialized ||
      type.rawBits() != Type::kObj || !type.clsSpec()) {
    return nullptr;
  }
  auto const spec = type.clsSpec();
  auto const cls = spec.cls();
  if (!classHasPersistentRDS(cls) || !isNormalClass(cls) ||
      cls->isClosureClass() ||
      PreClassEmitter::IsAnonymousClassName(cls->name()->slice())) {
    return nullptr;
  }
  auto const path = contProfUnitPath(*cls->preClass()->unit());
  if (!path) return nullptr;
  return std::make_shared<const ContProfClassGuard>(ContProfClassGuard{
    *path, cls->preClass()->name()->toCppString(),
    spec.exact() ? ContProfClassGuard::Kind::Exact : ContProfClassGuard::Kind::Sub
  });
}

/*
 * Snapshot basic local or stack types and guard categories. MBase preconditions
 * are unsupported for bytecode starts.
 */
template<class Guard>
std::optional<std::vector<Guard>> snapshotTypeGuards(
  const RegionDesc::Block& block,
  LTag tag,
  uint32_t limit
) {
  auto const isEntry = block.start().anyFuncEntry();
  std::map<uint32_t, Guard> guards;

  for (auto const& precondition : block.typePreConditions()) {
    auto const& location = precondition.location;
    if (location.tag() != tag) {
      if (location.tag() == LTag::MBase && !isEntry) return std::nullopt;
      continue;
    }

    uint32_t index;
    if (tag == LTag::Local) {
      index = location.localId();
      if (index >= limit) return std::nullopt;
    } else {
      auto const offset = location.stackIdx().offset;
      if (offset <= 0 || static_cast<uint32_t>(offset) > limit) {
        return std::nullopt;
      }
      index = static_cast<uint32_t>(offset);
    }

    auto const type = precondition.type;
    if (type == TBottom || !(type <= TCell)) return std::nullopt;
    auto const guardType = relaxToGuardable(type);
    if (guardType == TCell) continue;

    // Class/layout specializations are not retained in the basic type bits.
    auto const category = std::min(precondition.category, DataTypeSpecific);
    auto const bits = guardType.rawBits();
    if (!typeFitsConstraint(guardType, category)) {
      return std::nullopt;
    }

    auto const classGuard = snapshotClassGuard(type, precondition.category);
    auto [it, inserted] = guards.try_emplace(
      index, Guard{index, bits, category, classGuard}
    );
    if (!inserted) {
      if (it->second.type != bits) return std::nullopt;
      it->second.category = std::max(it->second.category, category);
      if (!it->second.classGuard || !classGuard ||
          *it->second.classGuard != *classGuard) {
        it->second.classGuard.reset();
      }
    }
  }

  std::vector<Guard> result;
  result.reserve(guards.size());
  for (auto const& [_, guard] : guards) result.push_back(guard);
  return result;
}

struct PostconditionFailure {
  const RegionDesc::TypedLocation* condition{nullptr};
  bool changed{false};
};

template<class PostCondition>
std::optional<std::vector<PostCondition>> snapshotPostConditions(
  const PostConditions& postConditions,
  LTag tag,
  uint32_t limit,
  PostconditionFailure* failure = nullptr,
  size_t* omittedSlots = nullptr
) {
  struct State {
    bool changed;
    Type::bits_t type;
  };

  std::map<uint32_t, State> states;

  auto const merge = [&](const TypedLocations& locations, bool changed) {
    for (auto const& condition : locations) {
      auto const& location = condition.location;
      if (location.tag() != tag) continue;
      auto const reject = [&] {
        if (failure) *failure = {&condition, changed};
        return false;
      };

      uint32_t index;
      if (tag == LTag::Local) {
        index = location.localId();
        if (index >= limit) return reject();
      } else {
        auto const offset = location.stackIdx().offset;
        // Temporary callee inputs can leave cleared slots outside this frame.
        if (offset > 0 && static_cast<uint32_t>(offset) > limit &&
            changed && condition.type == TCell) {
          if (omittedSlots) ++*omittedSlots;
          continue;
        }
        if (offset <= 0 || static_cast<uint32_t>(offset) > limit) return reject();
        index = static_cast<uint32_t>(offset);
      }

      auto const type = condition.type;
      if (type == TBottom || !(type <= TCell)) return reject();

      auto const bits = type.rawBits();
      auto [it, inserted] = states.emplace(index, State{changed, bits});

      if (!inserted) {
        it->second.changed = it->second.changed || changed;
        it->second.type |= bits;
      }
    }

    return true;
  };

  if (!merge(postConditions.refined, false) ||
      !merge(postConditions.changed, true)) {
    return std::nullopt;
  }

  std::vector<PostCondition> result;
  result.reserve(states.size());

  for (auto const& [index, state] : states) {
    if (!state.changed && state.type == Type::kCell) continue;
    result.push_back({index, state.changed, state.type});
  }

  return result;
}

void recordStackPostconditionFailure(
  const RegionDesc::Block& block,
  const PostconditionFailure& failure,
  int64_t executionCount,
  ContProfCaptureStats* stats
) {
  using Reason = ContProfStackPostconditionRejection;
  assertx(failure.condition);
  auto const& condition = *failure.condition;
  auto const offset = condition.location.stackIdx().offset;
  auto const limit = block.func()->maxStackCells();
  auto const reason = offset <= 0 ? Reason::NonpositiveOffset :
    static_cast<uint32_t>(offset) > limit ? Reason::PastMaxStackCells :
    condition.type == TBottom ? Reason::BottomType : Reason::NonCellType;
  auto const index = static_cast<size_t>(reason);
  if (stats) ++stats->stackPostconditionRejections[index];

  static std::atomic<size_t> logged[static_cast<size_t>(Reason::Count)]{};
  constexpr size_t kExamplesPerReason = 4;
  if (logged[index].fetch_add(1, std::memory_order_relaxed) >=
      kExamplesPerReason) return;
  static constexpr const char* names[] = {
    "nonpositive_offset", "past_max_stack_cells", "bottom_type", "non_cell_type"
  };
  Logger::Info(
    "cont-prof stack postcondition rejected: reason=%s start=%s last=%s "
    "initial_sp=%d slot=%d max_stack_cells=%u type=%s changed=%d count=%lld",
    names[index], show(block.start()).c_str(), show(block.last()).c_str(),
    block.initialSpOffset().offset, offset, limit,
    condition.type.dropConstVal().unspecialize().toString().c_str(),
    failure.changed,
    static_cast<long long>(executionCount)
  );
}

struct TranslationCandidate {
  TransID transId{kInvalidTransID};
  RegionDescPtr region;
  ContProfProfileTranslation translation;
};

auto startKey(const TranslationCandidate& candidate) {
  return candidate.translation.startKey();
}

// Group variants by start, then order them deterministically by count and shape.
bool candidateLess(
  const TranslationCandidate& lhs,
  const TranslationCandidate& rhs
) {
  auto const leftKey = startKey(lhs);
  auto const rightKey = startKey(rhs);
  if (leftKey != rightKey) return leftKey < rightKey;

  auto const& left = lhs.translation;
  auto const& right = rhs.translation;

  if (left.executionCount != right.executionCount) {
    return left.executionCount > right.executionCount;
  }
  return std::tie(left.regionLength, lhs.transId) <
    std::tie(right.regionLength, rhs.transId);
}

}

std::optional<ContProfProfileRecord>
snapshotContProfProfileRecord(
  const ProfData& profData,
  const Func& func,
  std::vector<TransID>* sourceTransIds,
  ContProfCaptureStats* stats,
  std::vector<TransID>* prologueSourceTransIds
) {
  if (sourceTransIds) sourceTransIds->clear();
  if (prologueSourceTransIds) prologueSourceTransIds->clear();
  if (stats) *stats = {};

  auto const reject = [&](ContProfCaptureRejection reason) {
    if (stats) ++stats->rejections[static_cast<size_t>(reason)];
  };

  auto funcKey = makeContProfFuncKey(func);
  if (!funcKey) {
    reject(ContProfCaptureRejection::InvalidFuncKey);
    return std::nullopt;
  }

  auto const transIds = profData.funcProfTransIDs(&func);
  if (transIds.empty()) {
    reject(ContProfCaptureRejection::NoProfileTranslations);
    return std::nullopt;
  }
  auto const ordering = FuncOrder::profileFunction(profData, &func);

  std::vector<TranslationCandidate> candidates;
  bool rejectedContinuation = false;

  for (auto const transId : transIds) {
    if (stats) ++stats->translationsExamined;
    auto const record = profData.transRec(transId);
    auto const start = record->srcKey();
    auto const mode = start.resumeMode();
    if (start.prologue() ||
        (mode != ResumeMode::None &&
         (mode != ResumeMode::Async || !func.isAsyncFunction() ||
          func.isEagerOnly()))) {
      reject(ContProfCaptureRejection::PrologueOrResumedTranslation);
      continue;
    }

    auto const region = record->region();
    if (!region || region->blocks().size() != 1) {
      reject(ContProfCaptureRejection::UnexpectedRegion);
      if (stats) {
        if (!region || region->blocks().empty()) {
          ++stats->missingRegions;
        } else {
          ++stats->multipleBlockRegions;
        }
      }
      TRACE(2, "cont-prof: %s trans %d has an unexpected region\n",
            func.fullName()->data(), transId);
      continue;
    }

    auto const block = region->entry();
    auto const stackOffset = block->initialSpOffset().offset;
    auto const invalidStackOffset = stackOffset < 0 ||
      static_cast<uint32_t>(stackOffset) > func.maxStackCells() ||
      (start.anyFuncEntry() && stackOffset != 0);
    if (block->start() != start ||
        invalidStackOffset ||
        block->length() <= 0) {
      reject(ContProfCaptureRejection::UnexpectedBlock);
      if (stats) {
        if (block->start() != start) {
          ++stats->mismatchedBlockStarts;
        } else if (invalidStackOffset) {
          ++stats->invalidStackOffsets;
        } else {
          ++stats->emptyBlocks;
        }
      }
      TRACE(2, "cont-prof: %s trans %d has an unexpected block\n",
            func.fullName()->data(), transId);
      continue;
    }

    TranslationCandidate candidate{};
    candidate.transId = transId;
    candidate.region = region;
    auto& translation = candidate.translation;
    translation.regionLength = static_cast<uint32_t>(block->length());
    translation.initialSpOffset = static_cast<uint32_t>(stackOffset);

    if (start.funcEntry()) {
      if (start.numEntryArgs() > func.numPositionalParams()) {
        reject(ContProfCaptureRejection::InvalidEntry);
        continue;
      }

      translation.startKind = ContProfStartKind::FuncEntry;
      translation.offsetOrNumEntryArgs = start.numEntryArgs();
    } else if (start.namedParamsFuncEntry()) {
      if (!func.hasOptionalNamedParameters() ||
          start.numEntryArgs() != func.numPositionalParams()) {
        reject(ContProfCaptureRejection::InvalidEntry);
        continue;
      }

      translation.startKind = ContProfStartKind::NamedParamsFuncEntry;
    } else {
      auto const offset = start.offset();

      if (!func.contains(offset) || func.isEntry(offset)) {
        reject(ContProfCaptureRejection::InvalidEntry);
        continue;
      }

      translation.startKind = mode == ResumeMode::Async
        ? ContProfStartKind::AsyncBytecode : ContProfStartKind::Bytecode;
      translation.offsetOrNumEntryArgs = static_cast<uint32_t>(offset);
    }

    auto localTypeGuards = snapshotTypeGuards<ContProfLocalTypeGuard>(
      *block, LTag::Local, start.anyFuncEntry()
        ? func.numFuncEntryInputs()
        : static_cast<uint32_t>(func.numLocals())
    );
    if (!localTypeGuards) {
      reject(ContProfCaptureRejection::InvalidLocalTypeGuards);
      continue;
    }

    if (!localTypeGuards->empty() && start.funcEntry()) {
      auto const numEntryArgs = start.numEntryArgs();
      if (numEntryArgs < func.numRequiredPositionalParams() ||
          start.trivialDVFuncEntry()) {
        reject(ContProfCaptureRejection::InvalidEntryTypeGuards);
        continue;
      }
    }

    translation.localTypeGuards = std::move(*localTypeGuards);

    auto stackTypeGuards = snapshotTypeGuards<ContProfStackTypeGuard>(
      *block, LTag::Stack, translation.initialSpOffset
    );
    if (!stackTypeGuards) {
      reject(ContProfCaptureRejection::InvalidStackTypeGuards);
      continue;
    }
    translation.stackTypeGuards = std::move(*stackTypeGuards);

    auto localPostConditions = snapshotPostConditions<ContProfLocalPostCondition>(
      block->postConds(), LTag::Local, func.numLocals()
    );
    if (!localPostConditions) {
      reject(ContProfCaptureRejection::InvalidLocalPostconditions);
      continue;
    }

    translation.localPostConditions = std::move(*localPostConditions);

    // FrameState also retains changed facts about slots beyond the exit depth.
    PostconditionFailure failure;
    size_t omittedSlots = 0;
    auto stackPostConditions = snapshotPostConditions<ContProfStackPostCondition>(
      block->postConds(), LTag::Stack, func.maxStackCells(), &failure,
      &omittedSlots
    );
    if (!stackPostConditions) {
      reject(ContProfCaptureRejection::InvalidStackPostconditions);
      auto const count = profData.transCounter(transId);
      recordStackPostconditionFailure(*block, failure, count, stats);
      rejectedContinuation |= !start.anyFuncEntry() && count > 0;
      continue;
    }
    translation.stackPostConditions = std::move(*stackPostConditions);

    auto const count = profData.transCounter(transId);
    assertx(count >= 0);
    if (count == 0) {
      reject(ContProfCaptureRejection::ZeroExecutionCount);
      continue;
    }
    translation.executionCount = static_cast<uint64_t>(count);
    translation.asmSize = record->asmSize();

    candidates.push_back(std::move(candidate));
    if (stats) {
      ++stats->translationsEligible;
      stats->stackPostconditionOmittedSlots += omittedSlots;
      stats->translationsWithOmittedStackPostconditions += omittedSlots != 0;
    }
  }

  if (stats) {
    stats->stackPostconditionNoCandidates = candidates.empty() &&
      stats->rejections[static_cast<size_t>(
        ContProfCaptureRejection::InvalidStackPostconditions
      )] != 0;
    stats->stackPostconditionNoContinuations = rejectedContinuation &&
      std::none_of(candidates.begin(), candidates.end(), [](auto const& c) {
        return c.translation.isBytecode();
      });
  }

  if (candidates.empty()) {
    reject(ContProfCaptureRejection::NoEligibleCandidates);
    return std::nullopt;
  }

  std::sort(candidates.begin(), candidates.end(), candidateLess);

  ContProfProfileRecord result{};
  result.header.funcKey = std::move(*funcKey);
  result.ordering = ordering;

  result.translations.reserve(candidates.size());
  for (size_t i = 0; i < candidates.size(); ++i) {
    auto const& translation = candidates[i].translation;
    result.translations.push_back(translation);
    if (stats) {
      if (translation.initialSpOffset != 0) ++stats->translationsNonzeroStack;
      if (i && startKey(candidates[i - 1]) == startKey(candidates[i])) {
        ++stats->translationsAdditionalVariantsRetained;
      }
    }
  }

  if (stats) stats->translationsRetained = candidates.size();

  hphp_fast_map<TransID, uint32_t> localIndices;
  localIndices.reserve(candidates.size());
  for (size_t i = 0; i < candidates.size(); ++i) {
    localIndices.emplace(
      candidates[i].transId, static_cast<uint32_t>(i)
    );
  }

  for (size_t i = 0; i < candidates.size(); ++i) {
    auto const& candidate = candidates[i];
    if (!candidate.translation.isBytecode()) {
      continue;
    }

    auto const predecessors = findPredTrans(*candidate.region, &profData);
    auto& incoming = result.translations[i].incoming;

    for (auto const predecessor : predecessors) {
      auto const local = localIndices.find(predecessor);
      if (local != localIndices.end()) incoming.push_back(local->second);
    }

    std::sort(incoming.begin(), incoming.end());
  }
  auto const maxArgs = std::min(
    func.numNonVariadicParams() + 1,
    static_cast<uint32_t>(func.numPrologues() - 1)
  );
  std::vector<TransID> callerTransIds;
  std::vector<TransID> prologueTransIds;
  hphp_fast_set<TCA> callerSites;
  auto const addCallerSite = [&](TCA call) {
    if (!callerSites.insert(call).second) {
      if (stats) ++stats->duplicateCallerSites;
      return;
    }
    callerTransIds.push_back(profData.jmpTransID(call));
  };
  for (uint32_t numArgs = 0; numArgs <= maxArgs; ++numArgs) {
    auto const transId = profData.proflogueTransId(&func, numArgs);
    if (transId == kInvalidTransID) continue;
    auto const prologue = profData.transRec(transId);
    assertx(prologue->isProflogue());
    auto const count = profData.transCounter(transId);
    assertx(count >= 0);
    result.prologues.push_back({
      numArgs, static_cast<uint64_t>(count), prologue->asmSize()
    });
    if (prologueSourceTransIds) prologueTransIds.push_back(transId);

    auto lock = prologue->lockCallerList();
    auto const& callers = prologue->profCallers();
    if (stats) stats->prologueCallerSites += callers.size();
    callerTransIds.insert(callerTransIds.end(), callers.begin(), callers.end());
    for (auto const call : prologue->mainCallers()) {
      if (stats) ++stats->prologueCallerSites;
      addCallerSite(call);
    }
  }

  auto const addEntryCallers = [&](SrcKey start) {
    auto const sr = tc::findSrcRec(start);
    if (!sr) return;
    auto lock = sr->readlock();
    for (auto const& branch : sr->incomingBranches()) {
      if (branch.type() != IncomingBranch::Tag::CALL) continue;
      if (stats) ++stats->entryCallerSites;
      addCallerSite(branch.toSmash());
    }
  };
  for (auto numArgs = func.numRequiredPositionalParams();
       numArgs <= func.numPositionalParams(); ++numArgs) {
    addEntryCallers(SrcKey{&func, numArgs, false, SrcKey::FuncEntryTag{}});
  }
  if (func.hasOptionalNamedParameters()) {
    addEntryCallers(SrcKey{
      &func, func.numPositionalParams(), true, SrcKey::FuncEntryTag{}
    });
  }

  std::map<ContProfFuncKey, uint64_t> callerCounts;
  for (auto const transId : callerTransIds) {
    if (transId == kInvalidTransID) {
      if (stats) ++stats->unmappedCallers;
      continue;
    }
    auto const callerRecord = profData.transRec(transId);
    if (!callerRecord || !callerRecord->isProfile()) {
      if (stats) ++stats->nonProfileCallers;
      continue;
    }
    auto const funcId = callerRecord->funcId();
    if (!Func::isFuncIdValid(funcId)) {
      if (stats) ++stats->invalidCallers;
      continue;
    }
    auto const caller = Func::fromFuncId(funcId);
    if (caller != callerRecord->func()) {
      if (stats) ++stats->invalidCallers;
      continue;
    }
    auto key = makeContProfFuncKey(*caller);
    if (!key) {
      if (stats) ++stats->invalidCallers;
      continue;
    }
    auto const count = profData.transCounter(transId);
    if (count <= 0) {
      if (stats) ++stats->zeroCountCallers;
      continue;
    }
    if (stats) ++stats->retainedCallerSites;
    auto& total = callerCounts[std::move(*key)];
    total += std::min(
      static_cast<uint64_t>(count), std::numeric_limits<uint64_t>::max() - total
    );
  }
  for (auto const& [key, count] : callerCounts) {
    result.callers.push_back({key, count});
  }
  if (stats) stats->callerEdges = result.callers.size();

  auto const capturedAtMs =
    std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now().time_since_epoch()
    ).count();

  result.header.capturedAtMs = static_cast<uint64_t>(capturedAtMs);

  if (!isValidContProfProfileRecord(result)) {
    reject(ContProfCaptureRejection::InvalidFinalRecord);
    return std::nullopt;
  }

  if (sourceTransIds) {
    sourceTransIds->reserve(candidates.size());
    for (auto const& candidate : candidates) {
      sourceTransIds->push_back(candidate.transId);
    }
  }
  if (prologueSourceTransIds) {
    *prologueSourceTransIds = std::move(prologueTransIds);
  }

  return result;
}

}
