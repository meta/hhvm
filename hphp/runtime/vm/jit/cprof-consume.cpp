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

#include "hphp/runtime/vm/jit/cprof-consume.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <folly/ScopeGuard.h>

#include "hphp/runtime/base/file-util.h"
#include "hphp/runtime/base/program-functions.h"
#include "hphp/runtime/base/runtime-option.h"
#include "hphp/runtime/base/static-string-table.h"
#include "hphp/runtime/base/unit-cache.h"
#include "hphp/runtime/base/unit-preloader.h"
#include "hphp/runtime/base/vm-worker.h"
#include "hphp/runtime/vm/class.h"
#include "hphp/runtime/vm/debugger-hook.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/jit/cprof-checkpoint.h"
#include "hphp/runtime/vm/jit/cprof-controller.h"
#include "hphp/runtime/vm/jit/cprof-counter.h"
#include "hphp/runtime/vm/jit/cprof-key.h"
#include "hphp/runtime/vm/jit/cprof-reader.h"
#include "hphp/runtime/vm/jit/cprof-replay.h"
#include "hphp/runtime/vm/jit/cprof-target-profile.h"
#include "hphp/runtime/vm/jit/func-order.h"
#include "hphp/runtime/vm/jit/inlining-decider.h"
#include "hphp/runtime/vm/jit/mcgen-translate.h"
#include "hphp/runtime/vm/jit/prof-data-target-profile.h"
#include "hphp/runtime/vm/jit/prof-data.h"
#include "hphp/runtime/vm/jit/region-selection.h"
#include "hphp/runtime/vm/jit/srcdb.h"
#include "hphp/runtime/vm/jit/tc.h"
#include "hphp/runtime/vm/jit/vm-protect.h"
#include "hphp/runtime/vm/jit/write-lease.h"
#include "hphp/runtime/vm/preclass-emitter.h"
#include "hphp/runtime/vm/preclass.h"
#include "hphp/runtime/vm/srckey.h"
#include "hphp/runtime/vm/type-profile.h"
#include "hphp/runtime/vm/unit.h"
#include "hphp/util/assertions.h"
#include "hphp/util/boot-stats.h"
#include "hphp/util/configs/jit.h"
#include "hphp/util/configs/repo.h"
#include "hphp/util/configs/server.h"
#include "hphp/util/logger.h"
#include "hphp/util/process.h"
#include "hphp/util/random.h"
#include "hphp/util/service-data.h"

namespace HPHP::jit::cprof {

namespace {

enum class StartupEligibility {
  Active,
  NotServerMode,
  NotRepoAuthoritative,
  ZeroMaxFunctions,
  EmptyDirectory,
  JitDisabled,
  PgoDisabled,
  RetranslateAllEnabled,
  JumpstartEnabled,
  DebuggerAttached,
};

StartupEligibility contProfStartupEligibility() {
  if (!Cfg::Server::Mode) return StartupEligibility::NotServerMode;
  if (!Cfg::Repo::Authoritative) {
    return StartupEligibility::NotRepoAuthoritative;
  }
  if (!Cfg::Jit::ContProfStartupMaxFunctions) {
    return StartupEligibility::ZeroMaxFunctions;
  }
  if (Cfg::Jit::ContProfCheckpointDirectory.empty()) {
    return StartupEligibility::EmptyDirectory;
  }
  if (!Cfg::Jit::Enabled) return StartupEligibility::JitDisabled;
  if (!Cfg::Jit::PGO) return StartupEligibility::PgoDisabled;
  if (mcgen::retranslateAllEnabled()) {
    return StartupEligibility::RetranslateAllEnabled;
  }
  if (RuntimeOption::EvalJitSerdesMode != JitSerdesMode::Off) {
    return StartupEligibility::JumpstartEnabled;
  }
  if (Cfg::Jit::DisabledByVSDebug && isDebuggerAttachedProcess()) {
    return StartupEligibility::DebuggerAttached;
  }
  return StartupEligibility::Active;
}

// Snapshots of the most recent startup that reached each stage.
auto const s_startupPreparedFuncs =
  ContProfCounter("jit.cprof.startup.prepared_funcs");
auto const s_startupPublishedFuncs =
  ContProfCounter("jit.cprof.startup.published_funcs");
// Prepared functions withheld from import for ordinary profiling. Selection
// does not guarantee execution, profiling-budget headroom, or a fresh capture.
auto const s_refreshSelected =
  ContProfCounter("jit.cprof.startup.refresh_selected");
// Configuration eligibility, not whether replay is currently running. The
// replay guard or reader can still prevent an eligible startup from importing.
auto const s_startupActive =
  ContProfCounter("jit.cprof.startup.active");
// The event totals below are cumulative. Inactive reasons are first-match and
// counted only at startup, never by calls to the public eligibility predicate.
auto const s_startupAttempts =
  ContProfCounter("jit.cprof.startup.attempts");
auto const s_startupInactive =
  ContProfCounter("jit.cprof.startup.inactive");
ContProfCounter const s_startupInactiveReasons[] = {
  ContProfCounter{nullptr}, // StartupEligibility::Active
  ContProfCounter("jit.cprof.startup.inactive.not_server_mode"),
  ContProfCounter("jit.cprof.startup.inactive.not_repo_authoritative"),
  ContProfCounter("jit.cprof.startup.inactive.zero_max_functions"),
  ContProfCounter("jit.cprof.startup.inactive.empty_directory"),
  ContProfCounter("jit.cprof.startup.inactive.jit_disabled"),
  ContProfCounter("jit.cprof.startup.inactive.pgo_disabled"),
  ContProfCounter("jit.cprof.startup.inactive.retranslate_all_enabled"),
  ContProfCounter("jit.cprof.startup.inactive.jumpstart_enabled"),
  ContProfCounter("jit.cprof.startup.inactive.debugger_attached"),
};
auto const s_startupErrors =
  ContProfCounter("jit.cprof.startup.errors");
auto const s_startupProfDataUnavailable =
  ContProfCounter("jit.cprof.startup.prof_data_unavailable");
// Deduplicated unit paths per load call, including target-profile dependencies.
auto const s_unitsRequested =
  ContProfCounter("jit.cprof.startup.units_requested");
auto const s_unitsReady =
  ContProfCounter("jit.cprof.startup.units_ready");
auto const s_unitLoadFailures =
  ContProfCounter("jit.cprof.startup.unit_load_failures");
auto const s_unitMergeFailures =
  ContProfCounter("jit.cprof.startup.unit_merge_failures");
// Records are examined in hotness order. Each rejected record has one reason;
// records_incompatible also has a detailed first-failure counter in the reader.
auto const s_recordsExamined =
  ContProfCounter("jit.cprof.startup.records_examined");
auto const s_closureContextRecords =
  ContProfCounter("jit.cprof.startup.rejected.closure_context");
auto const s_missingUnitRecords =
  ContProfCounter("jit.cprof.startup.rejected.missing_unit");
auto const s_unresolvedRecords =
  ContProfCounter("jit.cprof.startup.rejected.unresolved_or_stale");
auto const s_resolveExceptions =
  ContProfCounter("jit.cprof.startup.rejected.resolve_exception");
auto const s_incompatibleRecords =
  ContProfCounter("jit.cprof.startup.records_incompatible");
// Records not examined after the preparation cap, not known-compatible drops.
auto const s_limitUnexamined =
  ContProfCounter("jit.cprof.startup.limit_unexamined");
// Prepared translations can belong to functions later skipped during import.
auto const s_translationsPrepared =
  ContProfCounter("jit.cprof.startup.translations_prepared");
// Guard hints prepared, including functions later withheld from import.
auto const s_classGuardsRestored =
  ContProfCounter("jit.cprof.startup.class_guards.restored");
auto const s_classGuardsUnavailable =
  ContProfCounter("jit.cprof.startup.class_guards.unavailable");
auto const s_translationsImported =
  ContProfCounter("jit.cprof.startup.translations_imported");
auto const s_installedFuncs =
  ContProfCounter("jit.cprof.startup.installed_funcs");
// Every normally returned install attempt is installed or has one skip reason.
auto const s_installAttempts =
  ContProfCounter("jit.cprof.startup.install_attempts");
auto const s_installSkippedLease =
  ContProfCounter("jit.cprof.startup.install_skipped.lease");
auto const s_installSkippedUnavailable =
  ContProfCounter("jit.cprof.startup.install_skipped.unavailable");
auto const s_installSkippedTouched =
  ContProfCounter("jit.cprof.startup.install_skipped.already_touched");
auto const s_installSkippedCounter =
  ContProfCounter("jit.cprof.startup.install_skipped.counter_default");
auto const s_installSkippedSrcRec =
  ContProfCounter("jit.cprof.startup.install_skipped.src_rec");
// Optimize attempts include pre-optimization skips. No-code counts completed
// optimizations with no translation at any imported start, not thrown failures.
auto const s_optimizeAttempts =
  ContProfCounter("jit.cprof.startup.optimize_attempts");
auto const s_optimizeSkippedUnavailable =
  ContProfCounter("jit.cprof.startup.optimize_skipped.unavailable");
auto const s_optimizeSkippedProfileState =
  ContProfCounter("jit.cprof.startup.optimize_skipped.profile_state");
auto const s_optimizeNoCode =
  ContProfCounter("jit.cprof.startup.optimize_no_code");
// Prepared profile entries erased across translations, not distinct call sites.
auto const s_methConflicts =
  ContProfCounter("jit.cprof.target.meth.method_conflicts");

// Restore counters count individual extension payloads, not batches or keys.
auto const s_restoreAttempts =
  ContProfCounter("jit.cprof.extensions.restore_attempts");
auto const s_restoredExtensions =
  ContProfCounter("jit.cprof.extensions.restored_extensions");
auto const s_restoreSkippedExisting =
  ContProfCounter("jit.cprof.extensions.restore_skipped_existing");
// Missing or disabled extensions.
auto const s_restoreSkippedUnavailable =
  ContProfCounter("jit.cprof.extensions.restore_skipped_unavailable");
auto const s_restoreFailures =
  ContProfCounter("jit.cprof.extensions.restore_failures");

void recordPreparedAge(uint64_t capturedAtMs, uint64_t nowMs) {
  // Mean age at preparation, including repeated attempts and functions later
  // withheld from import. Use the frozen capture time, not the file's age.
  static auto const age = ServiceData::createTimeSeries(
    "jit.cprof.startup.prepared_age_seconds",
    {ServiceData::StatsType::AVG}, {std::chrono::seconds{0}}
  );
  age->addValue((nowMs - std::min(capturedAtMs, nowMs)) / 1000);
}

void restoreExtensions(
  const ExtensionRegistry::SerializedExtensions& extensions
) noexcept {
  for (auto const& payload : extensions) {
    s_restoreAttempts->increment();
    try {
      auto const extension = ExtensionRegistry::get(payload.name.c_str());
      if (extension && extension->getWarmupData()) {
        s_restoreSkippedExisting->increment();
        continue;
      }
      if (!ExtensionRegistry::deserialize(payload)) {
        s_restoreSkippedUnavailable->increment();
        continue;
      }
      s_restoredExtensions->increment();
    } catch (const std::exception& exception) {
      s_restoreFailures->increment();
      Logger::Warning("cont-prof extension restore failed: %s", exception.what());
    } catch (...) {
      s_restoreFailures->increment();
      Logger::Warning("cont-prof extension restore failed");
    }
  }
}

struct LoadedUnits {
  size_t pathsRequested{0};
  std::map<std::string, Unit*> units;
};

LoadedUnits loadStartupUnits(
  const std::vector<ContProfProfileRecord>& records,
  const std::vector<std::string>& unitPaths
) {
  LoadedUnits result{};

  std::set<std::string> paths{unitPaths.begin(), unitPaths.end()};
  auto const addPaths = [&] (const ContProfFuncKey& key) {
    paths.emplace(key.resolutionUnitPath);
    if (key.bytecodeUnitPath) paths.emplace(*key.bytecodeUnitPath);
  };
  for (auto const& record : records) {
    auto const& key = record.header.funcKey;
    // Skip class-scoped closures to avoid populating the cache.
    if (key.closureContextName) continue;
    addPaths(key);
    for (auto const& translation : record.translations) {
      for (auto const& guard : translation.localTypeGuards) {
        if (guard.classGuard) paths.emplace(guard.classGuard->unitPath);
      }
      for (auto const& guard : translation.stackTypeGuards) {
        if (guard.classGuard) paths.emplace(guard.classGuard->unitPath);
      }
      for (auto const& profile : translation.targetProfiles) {
        for (auto const& path : contProfTargetProfileUnitPaths(profile)) {
          paths.emplace(path);
        }
      }
    }
    for (auto const& prologue : record.prologues) {
      for (auto const& profile : prologue.targetProfiles) {
        for (auto const& path : contProfTargetProfileUnitPaths(profile)) {
          paths.emplace(path);
        }
      }
    }
  }
  result.pathsRequested = paths.size();
  s_unitsRequested->addValue(paths.size());

  auto const threads = Cfg::Jit::MaxUnitLoaderThreads;
  std::vector<Unit*> units(paths.size());
  {
    BootStats::Block timer{"cprof_load_units", Cfg::Server::Mode, true};
    UnitPreloader preloader{threads};
    size_t index{};
    for (auto const& path : paths) {
      auto& unit = units[index++];
      if (FileUtil::isSystemName(path)) {
        if (!Cfg::Repo::Authoritative) continue;
        try {
          unit = lookupSyslibUnit(makeStaticString(path));
        } catch (const std::exception& exception) {
          Logger::FWarning(
            "cont-prof systemlib unit load failed for {}: {}",
            path, exception.what()
          );
        } catch (...) {
          Logger::FWarning("cont-prof systemlib unit load failed for {}", path);
        }
        continue;
      }
      preloader.enqueue(
        makeStaticString(Cfg::Server::SourceRoot + path), &unit
      );
    }
    preloader.wait();
  }
  auto const loaded =
    units.size() - std::count(units.begin(), units.end(), nullptr);
  s_unitLoadFailures->addValue(units.size() - loaded);

  // Merge all units before resolving functions so class lookups are available.
  {
    BootStats::Block timer{"cprof_merge_units", Cfg::Server::Mode, true};
    mergeUnits(units, threads);
  }
  size_t index{};
  for (auto const& path : paths) {
    if (auto const unit = units[index++]) result.units.emplace(path, unit);
  }
  s_unitMergeFailures->addValue(loaded - result.units.size());

  s_unitsReady->addValue(result.units.size());
  return result;
}

void discardConflictingMethProfiles(ContProfStartupCandidate& candidate) {
  using Site = std::tuple<uint64_t, ResumeMode, Offset, const StringData*>;
  auto const site = [](auto const& translation, auto const& profile) {
    // Synthetic offsets are shared by distinct entry arities.
    auto const entry = profile.bytecodeOffset < 0
      ? translation.start.toAtomicInt() : uint64_t{0};
    return Site{
      entry, translation.start.resumeMode(), profile.bytecodeOffset, profile.name
    };
  };
  std::map<Site, const Func*> methods;
  for (auto const& translation : candidate.translations) {
    for (auto const& profile : translation.targetProfiles) {
      if (!profile.meth) continue;
      auto const func = profile.meth->uniqueMeth();
      auto const [it, inserted] = methods.emplace(
        site(translation, profile), func
      );
      if (!inserted && it->second != func) it->second = nullptr;
    }
  }

  // Different methods could reduce to BaseMeth/InterfaceMeth, whose broader
  // dispatch assumptions aren't established by the imported function keys.
  for (auto& translation : candidate.translations) {
    auto const removed = std::erase_if(
      translation.targetProfiles, [&] (auto const& profile) {
        return profile.meth && !methods.at(site(translation, profile));
      }
    );
    s_methConflicts->addValue(removed);
  }
}

const Class* resolveClassGuard(
  const ContProfClassGuard& guard,
  const std::map<std::string, Unit*>& units
) {
  if (!Cfg::Repo::Authoritative) return nullptr;
  auto const unit = units.find(guard.unitPath);
  if (unit == units.end()) return nullptr;
  auto const name = lookupStaticString(folly::StringPiece{guard.className});
  auto const cls = name ? Class::lookup(name) : nullptr;
  if (!classHasPersistentRDS(cls) || !isNormalClass(cls) ||
      cls->isClosureClass() ||
      PreClassEmitter::IsAnonymousClassName(cls->name()->slice())) {
    return nullptr;
  }
  auto const preClass = cls->preClass();
  if (preClass->unit() != unit->second || !preClass->name()->same(name)) {
    return nullptr;
  }
  return cls;
}

template<class Guard>
RegionDesc::GuardedLocation prepareGuard(
  Location location,
  const Guard& guard,
  const std::map<std::string, Unit*>& units
) {
  RegionDesc::GuardedLocation result{
    location, Type{guard.type, PtrLocation::Bottom}, guard.category
  };
  if (!guard.classGuard) return result;
  auto const cls = resolveClassGuard(*guard.classGuard, units);
  if (!cls) {
    s_classGuardsUnavailable->increment();
    return result;
  }
  // Fresh IR uses this class's current layout and emits the input class check.
  result.type = guard.classGuard->kind == ContProfClassGuard::Kind::Exact
    ? Type::ExactObj(cls) : Type::SubObj(cls);
  result.category = DataTypeSpecialized;
  s_classGuardsRestored->increment();
  return result;
}

ContProfStartupCandidate prepareCandidate(
  const ContProfProfileRecord& record,
  Func& func,
  const std::map<std::string, Unit*>& units
) {
  ContProfStartupCandidate result{};
  result.func = &func;
  result.callers = record.callers;
  result.ordering = record.ordering;
  result.translations.reserve(record.translations.size());
  result.prologues.reserve(record.prologues.size());
  for (auto const& prologue : record.prologues) {
    ContProfStartupCandidate::Prologue prepared{
      prologue.numArgs, prologue.executionCount, prologue.asmSize
    };
    for (auto const& profile : prologue.targetProfiles) {
      auto target = prepareContProfTargetProfile(profile, units);
      if (target) prepared.targetProfiles.push_back(std::move(*target));
    }
    result.prologues.push_back(std::move(prepared));
  }

  // Rebuild each retained translation as a one-block profiling region.
  for (auto const& translation : record.translations) {
    auto const start = contProfTranslationSrcKey(translation, func);
    assertx(start);

    auto region = std::make_shared<RegionDesc>();
    auto const block = region->addBlock(
      *start,
      static_cast<int>(translation.regionLength),
      SBInvOffset{static_cast<int32_t>(translation.initialSpOffset)}
    );
    for (auto const& guard : translation.localTypeGuards) {
      block->addPreCondition(prepareGuard(
        Location::Local{guard.localId}, guard, units
      ));
    }
    for (auto const& guard : translation.stackTypeGuards) {
      block->addPreCondition(prepareGuard(
        Location::Stack{SBInvOffset{static_cast<int32_t>(guard.stackIndex)}},
        guard, units
      ));
    }

    PostConditions postConditions{};

    for (auto const& post : translation.localPostConditions) {
      auto const location = RegionDesc::TypedLocation{
        Location::Local{post.localId},
        Type{post.type, PtrLocation::Bottom},
      };

      if (post.changed) {
        postConditions.changed.push_back(location);
      } else {
        postConditions.refined.push_back(location);
      }
    }
    for (auto const& post : translation.stackPostConditions) {
      auto const location = RegionDesc::TypedLocation{
        Location::Stack{SBInvOffset{static_cast<int32_t>(post.stackIndex)}},
        Type{post.type, PtrLocation::Bottom},
      };
      if (post.changed) {
        postConditions.changed.push_back(location);
      } else {
        postConditions.refined.push_back(location);
      }
    }

    std::vector<ContProfPreparedTargetProfile> targetProfiles;
    targetProfiles.reserve(translation.targetProfiles.size());

    for (auto const& profile : translation.targetProfiles) {
      auto prepared = prepareContProfTargetProfile(profile, units);
      if (!prepared) continue;

      targetProfiles.push_back(std::move(*prepared));
    }

    result.translations.push_back({
      *start,
      std::move(region),
      static_cast<int64_t>(translation.executionCount),
      translation.incoming,
      std::move(postConditions),
      std::move(targetProfiles),
      translation.asmSize,
    });
  }

  discardConflictingMethProfiles(result);
  s_translationsPrepared->addValue(result.translations.size());
  return result;
}

void installCandidateProfileData(
  ProfData& profData,
  const ContProfStartupCandidate& candidate,
  int64_t counterDefault
) {
  auto const numTranslations = candidate.translations.size();

  std::vector<TransID> transIds;
  transIds.reserve(numTranslations);
  for (size_t i = 0; i < numTranslations; ++i) {
    transIds.push_back(profData.allocTransID());
  }

  auto const targetProfiles = profData.targetProfile();
  assertx(targetProfiles);

  for (size_t i = 0; i < numTranslations; ++i) {
    auto const& translation = candidate.translations[i];

    for (auto const& profile : translation.targetProfiles) {
      (void)installContProfTargetProfile(
        profile,
        transIds[i],
        *targetProfiles
      );
    }

    // Predecessor indices are record-local and were bounds-checked against
    // record.translations.size() during validation.
    RegionDesc::BlockIdSet incoming;
    incoming.reserve(translation.incoming.size());
    for (auto const predecessor : translation.incoming) {
      incoming.insert(transIds.at(predecessor));
    }

    *profData.transCounterAddr(transIds[i]) =
      counterDefault - translation.executionCount;

    translation.region->incoming(std::move(incoming));
    profData.addTransProfile(
      transIds[i],
      translation.region,
      translation.postConditions,
      translation.asmSize
    );
  }

  for (auto const& prologue : candidate.prologues) {
    auto const transId = profData.allocTransID();
    for (auto const& profile : prologue.targetProfiles) {
      (void)installContProfTargetProfile(profile, transId, *targetProfiles);
    }
    auto const start = SrcKey{
      candidate.func, prologue.numArgs, SrcKey::PrologueTag{}
    };
    profData.addTransProfPrologue(
      transId, start, prologue.numArgs, prologue.asmSize
    );
    *profData.transCounterAddr(transId) =
      counterDefault - static_cast<int64_t>(prologue.executionCount);
  }
}

bool installCandidate(
  ProfData& profData,
  const ContProfStartupCandidate& candidate
) {
  s_installAttempts->increment();
  auto const func = candidate.func;

  VMProtect protect;
  LeaseHolder lease{func, TransKind::Optimize, true};
  if (!lease) {
    s_installSkippedLease->increment();
    return false;
  }

  auto const funcId = func->getFuncId();

  // Only import into a Func the JIT hasn't touched; the profData identity
  // checks catch a discard racing the caller's check.
  if (!Func::isFuncIdValid(funcId) || Func::fromFuncId(funcId) != func ||
      jit::profData() != &profData || globalProfData() != &profData) {
    s_installSkippedUnavailable->increment();
    return false;
  }
  if (profData.profiling(funcId) || profData.optimized(funcId) ||
      !profData.funcProfTransIDs(func).empty()) {
    s_installSkippedTouched->increment();
    return false;
  }

  auto const counterDefault = profData.counterDefault();
  if (counterDefault < 0) {
    s_installSkippedCounter->increment();
    return false;
  }

  // Create every SrcRec before mutating ProfData, with the validated stack depth
  // used by its translate stub.
  for (auto const& translation : candidate.translations) {
    if (!tc::createSrcRec(
          translation.start, translation.region->entry()->initialSpOffset())) {
      s_installSkippedSrcRec->increment();
      return false;
    }
  }

  SCOPE_FAIL {
    always_assert_flog(
      false, "cont-prof startup failed during ProfData installation"
    );
  };
  installCandidateProfileData(profData, candidate, counterDefault);
  profData.setProfiling(func);
  s_installedFuncs->increment();
  s_translationsImported->addValue(candidate.translations.size());
  return true;
}

size_t optimizeCandidates(
  ProfData& profData,
  const std::vector<const ContProfStartupCandidate*>& candidates
) {
  std::vector<const ContProfStartupCandidate*> ready;
  std::vector<FuncOrder::FunctionProfile> functions;
  std::map<ContProfFuncKey, size_t> indices;
  ready.reserve(candidates.size());
  functions.reserve(candidates.size());
  for (auto const candidate : candidates) {
    if (jit::profData() != &profData || globalProfData() != &profData) {
      s_startupProfDataUnavailable->increment();
      break;
    }
    auto const func = candidate->func;
    auto const funcId = func->getFuncId();
    if (!Func::isFuncIdValid(funcId) || Func::fromFuncId(funcId) != func) {
      s_optimizeAttempts->increment();
      s_optimizeSkippedUnavailable->increment();
      continue;
    }
    if (!profData.profiling(funcId) || profData.optimized(funcId) ||
        profData.funcProfTransIDs(func).empty()) {
      s_optimizeAttempts->increment();
      s_optimizeSkippedProfileState->increment();
      continue;
    }
    ready.push_back(candidate);
    functions.push_back(candidate->ordering);
    if (auto const key = makeContProfFuncKey(*func)) {
      indices.emplace(*key, ready.size() - 1);
    }
  }

  SCOPE_FAIL {
    always_assert_flog(
      false, "cont-prof startup failed during optimization"
    );
  };
  if (ready.empty()) return 0;

  // Caller weights are hints: only exact endpoints in this pass participate.
  // Withheld, stale and uninstalled functions must not affect its ordering.
  std::vector<FuncOrder::CallEdge> edges;
  for (size_t callee = 0; callee < ready.size(); ++callee) {
    for (auto const& caller : ready[callee]->callers) {
      auto const it = indices.find(caller.funcKey);
      if (it == indices.end()) continue;
      edges.push_back({it->second, callee, caller.count});
    }
  }

  // Use RTA's ordering and inlining heuristics for this imported population.
  auto const order = FuncOrder::compute(functions, edges);
  profData.setBaseProfCount(order.baseProfCount);
  jit::hash_map<FuncId, uint32_t> targetCounts;
  for (size_t i = 0; i < ready.size(); ++i) {
    if (auto const count = order.targetCounts[i]) {
      targetCounts.emplace(ready[i]->func->getFuncId(), count);
    }
  }
  setInliningMetadata(order.baseProfCount, targetCounts);
  std::vector<Func*> funcs;
  funcs.reserve(order.order.size());
  for (auto const index : order.order) {
    funcs.push_back(ready[index]->func);
  }
  assertx(funcs.size() == ready.size());

  auto const numThreads = Cfg::Jit::WorkerThreadsForSerdes
    ? Cfg::Jit::WorkerThreadsForSerdes : Process::GetCPUCount();
  mcgen::optimizeFuncs(funcs, numThreads);
  s_optimizeAttempts->addValue(funcs.size());

  size_t published = 0;
  for (auto const candidate : ready) {
    auto const& translations = candidate->translations;
    if (std::any_of(translations.begin(), translations.end(), [](auto const& t) {
      auto const srcRec = tc::findSrcRec(t.start);
      return srcRec && srcRec->numTrans() != 0;
    })) {
      ++published;
    } else {
      s_optimizeNoCode->increment();
    }
  }
  return published;
}

}

bool contProfStartupActive() {
  return contProfStartupEligibility() == StartupEligibility::Active;
}

ContProfStartupCandidates prepareContProfStartupCandidates(
  const std::vector<ContProfProfileRecord>& records,
  size_t maxFunctions,
  const std::vector<std::string>& unitPaths,
  const ExtensionRegistry::SerializedExtensions& extensions
) {
  restoreExtensions(extensions);
  if (records.empty() || !maxFunctions) {
    return prepareContProfStartupCandidates(records, {}, maxFunctions);
  }
  auto const loaded = [&] {
    BootStats::Block timer{"cprof_resolve", Cfg::Server::Mode, true};
    return loadStartupUnits(records, unitPaths);
  }();
  BootStats::Block timer{"cprof_prepare", Cfg::Server::Mode, true};
  auto result = prepareContProfStartupCandidates(
    records, loaded.units, maxFunctions
  );
  result.unitsRequested = loaded.pathsRequested;
  result.unitsReady = loaded.units.size();
  return result;
}

ContProfStartupCandidates prepareContProfStartupCandidates(
  const std::vector<ContProfProfileRecord>& records,
  const std::map<std::string, Unit*>& units,
  size_t maxFunctions
) {
  ContProfStartupCandidates result{};
  if (!maxFunctions) {
    s_limitUnexamined->addValue(records.size());
    return result;
  }
  result.candidates.reserve(std::min(records.size(), maxFunctions));
  auto const nowMs = static_cast<uint64_t>(
    std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::system_clock::now().time_since_epoch()
    ).count()
  );

  std::vector<const ContProfProfileRecord*> ordered;
  ordered.reserve(records.size());
  for (auto const& record : records) ordered.push_back(&record);
  std::sort(ordered.begin(), ordered.end(), [](auto const lhs, auto const rhs) {
    auto const lhsSamples = lhs->ordering.samples;
    auto const rhsSamples = rhs->ordering.samples;
    if (lhsSamples != rhsSamples) {
      return lhsSamples > rhsSamples;
    }
    return lhs->header.funcKey < rhs->header.funcKey;
  });

  size_t examined{};
  for (auto const record : ordered) {
    ++examined;
    s_recordsExamined->increment();
    auto const& key = record->header.funcKey;
    if (key.closureContextName) {
      s_closureContextRecords->increment();
      continue;
    }

    auto const resolutionUnit = units.find(key.resolutionUnitPath);
    if (resolutionUnit == units.end()) {
      s_missingUnitRecords->increment();
      continue;
    }
    if (key.bytecodeUnitPath &&
        units.find(*key.bytecodeUnitPath) == units.end()) {
      s_missingUnitRecords->increment();
      continue;
    }

    Func* func{nullptr};
    try {
      func = resolveContProfFunc(key, *resolutionUnit->second);
      if (!func) {
        s_unresolvedRecords->increment();
        continue;
      }

      ++result.recordsResolved;
      if (!isContProfProfileRecordCompatible(*record, *func)) {
        s_incompatibleRecords->increment();
        continue;
      }
    } catch (...) {
      s_resolveExceptions->increment();
      continue;
    }

    result.candidates.push_back(prepareCandidate(*record, *func, units));
    recordPreparedAge(record->header.capturedAtMs, nowMs);
    if (result.candidates.size() == maxFunctions) {
      // These records were not examined, so they are not known-compatible drops.
      s_limitUnexamined->addValue(ordered.size() - examined);
      break;
    }
  }

  return result;
}

std::vector<const ContProfStartupCandidate*> installContProfStartupCandidates(
  ProfData& profData,
  const std::vector<ContProfStartupCandidate>& candidates,
  const std::vector<ContProfProfileRecord>& records
) {
  std::vector<const ContProfStartupCandidate*> installed;
  installed.reserve(candidates.size());

  if (candidates.empty()) return installed;
  if (jit::profData() != &profData || globalProfData() != &profData) {
    s_startupProfDataUnavailable->increment();
    return installed;
  }

  if (!profData.targetProfile()) {
    // Replay covers only a subset of sites, so a miss falls back to live
    // RDS rather than meaning "no data".
    profData.setTargetProfile(
      std::make_unique<ProfDataTargetProfile>(/*liveFallback=*/true)
    );
  }

  auto const retain = !records.empty() && contProfActive();
  for (auto const& candidate : candidates) {
    if (jit::profData() != &profData || globalProfData() != &profData) {
      s_startupProfDataUnavailable->increment();
      break;
    }
    if (retain) {
      auto const key = makeContProfFuncKey(*candidate.func);
      assertx(key);
      auto const record = std::lower_bound(
        records.begin(), records.end(), *key,
        [](auto const& record, auto const& key) {
          return record.header.funcKey < key;
        }
      );
      assertx(record != records.end() && record->header.funcKey == *key);
      retainContProfProfileRecord(*record);
      if (Cfg::Jit::ContProfReuseProbability < 1 &&
          !folly::Random::randBool(
            Cfg::Jit::ContProfReuseProbability, threadLocalRng64()
          )) {
        s_refreshSelected->increment();
        continue;
      }
    }
    if (installCandidate(profData, candidate)) installed.push_back(&candidate);
  }
  return installed;
}

void consumeContProfAtStartup() noexcept {
  if (!Cfg::Jit::ContProfStartupMaxFunctions &&
      !s_startupActive.initialized()) return;

  auto const eligibility = contProfStartupEligibility();
  auto const active = eligibility == StartupEligibility::Active;
  s_startupActive->setValue(active);
  if (!active) {
    s_startupInactive->increment();
    s_startupInactiveReasons[static_cast<size_t>(eligibility)]->increment();
    Logger::Info("cont-prof startup: inactive");
    return;
  }
  s_startupAttempts->increment();

  try {
    BootStats::Block timer{"cprof_startup", Cfg::Server::Mode, true};
    VMWorker([&] {
      ProfileNonVMThread nonVM;
      HphpSession session{Treadmill::SessionKind::TranslateWorker};

      ContProfReplayGuard replay{Cfg::Jit::ContProfCheckpointDirectory};
      if (!replay.active()) return;
      SCOPE_SUCCESS { replay.complete(); };

      auto const input = [&] {
        BootStats::Block timer{"cprof_read", Cfg::Server::Mode, true};
        return readContProfCheckpointDirectory(
          Cfg::Jit::ContProfCheckpointDirectory
        );
      }();
      if (!input) return;

      auto const prepared = prepareContProfStartupCandidates(
        input->records, Cfg::Jit::ContProfStartupMaxFunctions,
        input->unitPaths, input->extensions
      );
      s_startupPreparedFuncs->setValue(prepared.candidates.size());

      auto const profData = jit::profData();
      if (!profData || globalProfData() != profData) {
        s_startupProfDataUnavailable->increment();
        return;
      }

      setMayAcquireLease(true);
      SCOPE_EXIT { setMayAcquireLease(false); };

      // Make every imported callee's profiles available before compiling callers.
      auto const installed = [&] {
        BootStats::Block timer{"cprof_install", Cfg::Server::Mode, true};
        return installContProfStartupCandidates(
          *profData, prepared.candidates, input->records
        );
      }();

      auto const published = [&] {
        BootStats::Block timer{
          "cprof_optimize", Cfg::Server::Mode, true
        };
        return optimizeCandidates(*profData, installed);
      }();
      s_startupPublishedFuncs->setValue(published);

      Logger::Info(
        "Cont-prof startup published optimized code for %zu of "
        "%zu imported functions (%zu prepared, %zu candidates "
        "from %zu decoded records in %zu files, %zu resolved, "
        "%zu of %zu units ready)",
        published,
        installed.size(),
        prepared.candidates.size(),
        input->records.size(),
        input->recordsDecoded,
        input->filesRead,
        prepared.recordsResolved,
        prepared.unitsReady,
        prepared.unitsRequested
      );
    }).run();
  } catch (...) {
    s_startupErrors->increment();
    Logger::Warning("cont-prof startup consumption failed");
  }
}

}
