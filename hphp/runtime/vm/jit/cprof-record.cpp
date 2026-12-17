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

#include "hphp/runtime/vm/jit/cprof-record.h"

#include <cstddef>
#include <limits>

#include "hphp/runtime/base/types.h"
#include "hphp/runtime/vm/jit/guard-constraint.h"
#include "hphp/runtime/vm/jit/target-profile-key.h"
#include "hphp/util/assertions.h"

namespace HPHP::jit::cprof {

namespace {

bool validGuard(
  Type::bits_t bits,
  DataTypeCategory category,
  const std::shared_ptr<const ContProfClassGuard>& classGuard
) {
  if (bits.empty() || (bits & Type::kCell) != bits ||
      category > DataTypeSpecific) {
    return false;
  }
  if (classGuard &&
      (bits != Type::kObj || category != DataTypeSpecific ||
       !isValidContProfUnitPath(classGuard->unitPath) ||
       classGuard->className.empty() ||
       classGuard->className.find('\0') != std::string::npos ||
       (classGuard->kind != ContProfClassGuard::Kind::Exact &&
        classGuard->kind != ContProfClassGuard::Kind::Sub))) {
    return false;
  }
  auto const type = Type{bits, PtrLocation::Bottom};
  return relaxToGuardable(type) == type && typeFitsConstraint(type, category);
}

bool validPostCondition(Type::bits_t bits, bool changed) {
  return !bits.empty() && (bits & Type::kCell) == bits &&
    (changed || bits != Type::kCell);
}

}

uint32_t ContProfProfileTranslation::offset() const {
  assertx(startKind == ContProfStartKind::Bytecode);
  return offsetOrNumEntryArgs;
}

bool isValidContProfTargetProfileSite(ContProfStartKind start, int32_t offset) {
  return offset >= 0 ||
    (start == ContProfStartKind::FuncEntry &&
     offset == kTargetProfileFuncEntryOffset) ||
    (start == ContProfStartKind::NamedParamsFuncEntry &&
     offset == kTargetProfileNamedParamsFuncEntryOffset);
}

uint32_t ContProfProfileTranslation::numEntryArgs() const {
  assertx(startKind == ContProfStartKind::FuncEntry);
  return offsetOrNumEntryArgs;
}

uint64_t ContProfProfileRecord::functionExecutions() const {
  uint64_t result{};
  for (auto const& translation : translations) {
    if (translation.startKind == ContProfStartKind::Bytecode) continue;
    result += translation.executionCount;
  }
  return result;
}

bool ContProfProfileRecord::hasCanonicalTranslationOrder() const {
  for (size_t i = 1; i < translations.size(); ++i) {
    if (translations[i - 1].startKey() > translations[i].startKey()) {
      return false;
    }
  }
  return true;
}

bool isValidContProfProfileRecord(const ContProfProfileRecord& record) {
  if (!isValidContProfFuncKey(record.header.funcKey) ||
      record.header.capturedAtMs == 0 || record.translations.empty() ||
      record.ordering.size == 0 || record.ordering.samples == 0 ||
      !record.hasCanonicalTranslationOrder()) {
    return false;
  }

  uint64_t entryExecutions{};

  for (size_t i = 0; i < record.prologues.size(); ++i) {
    auto const& prologue = record.prologues[i];
    if (prologue.executionCount > std::numeric_limits<int64_t>::max() ||
        (i != 0 && record.prologues[i - 1].numArgs >= prologue.numArgs)) {
      return false;
    }
    auto const& profiles = prologue.targetProfiles;
    for (size_t j = 0; j < profiles.size(); ++j) {
      auto const& profile = profiles[j];
      if (profile.bytecodeOffset != kTargetProfilePrologueOffset ||
          !isValidContProfTargetProfile(profile) ||
          (j != 0 && !contProfTargetProfileKeyLess(profiles[j - 1], profile))) {
        return false;
      }
    }
  }

  for (size_t i = 0; i < record.callers.size(); ++i) {
    auto const& caller = record.callers[i];
    if (!isValidContProfFuncKey(caller.funcKey) || caller.count == 0 ||
        (i != 0 && !(record.callers[i - 1].funcKey < caller.funcKey))) {
      return false;
    }
  }

  for (auto const& translation : record.translations) {
    switch (translation.startKind) {
      case ContProfStartKind::FuncEntry:
        break;

      case ContProfStartKind::NamedParamsFuncEntry:
        if (translation.offsetOrNumEntryArgs != 0) return false;
        break;

      case ContProfStartKind::Bytecode:
        if (translation.offset() == 0 || translation.offset() >= kInvalidOffset) {
          return false;
        }
        break;

      default:
        return false;
    }

    if (translation.regionLength == 0 ||
        translation.regionLength > std::numeric_limits<int32_t>::max() ||
        translation.executionCount == 0 ||
        translation.initialSpOffset > std::numeric_limits<int32_t>::max() ||
        (translation.startKind != ContProfStartKind::Bytecode &&
         translation.initialSpOffset != 0)) {
      return false;
    }

    auto const& guards = translation.localTypeGuards;
    for (size_t i = 0; i < guards.size(); ++i) {
      auto const& guard = guards[i];
      if (!validGuard(guard.type, guard.category, guard.classGuard)) return false;
      if (i != 0 && guards[i - 1].localId >= guard.localId) {
        return false;
      }
    }
    auto const& stackGuards = translation.stackTypeGuards;
    for (size_t i = 0; i < stackGuards.size(); ++i) {
      auto const& guard = stackGuards[i];
      if (guard.stackIndex == 0 ||
          guard.stackIndex > translation.initialSpOffset ||
          !validGuard(guard.type, guard.category, guard.classGuard) ||
          (i != 0 && stackGuards[i - 1].stackIndex >= guard.stackIndex)) {
        return false;
      }
    }
    auto const& incoming = translation.incoming;
    if (translation.startKind != ContProfStartKind::Bytecode &&
        !incoming.empty()) {
      return false;
    }

    for (size_t i = 0; i < incoming.size(); ++i) {
      auto const predecessor = incoming[i];

      if (predecessor >= record.translations.size()) return false;

      if (i != 0 && incoming[i - 1] >= predecessor) {
        return false;
      }
    }

    auto const& posts = translation.localPostConditions;
    for (size_t i = 0; i < posts.size(); ++i) {
      auto const& post = posts[i];

      if (!validPostCondition(post.type, post.changed)) return false;

      if (i != 0 && posts[i - 1].localId >= post.localId) {
        return false;
      }
    }
    auto const& stackPosts = translation.stackPostConditions;
    for (size_t i = 0; i < stackPosts.size(); ++i) {
      auto const& post = stackPosts[i];
      if (post.stackIndex == 0 ||
          post.stackIndex > std::numeric_limits<int32_t>::max() ||
          !validPostCondition(post.type, post.changed) ||
          (i != 0 && stackPosts[i - 1].stackIndex >= post.stackIndex)) {
        return false;
      }
    }

    auto const& profiles = translation.targetProfiles;
    for (size_t i = 0; i < profiles.size(); ++i) {
      auto const& profile = profiles[i];

      if (!isValidContProfTargetProfileSite(
            translation.startKind, profile.bytecodeOffset
          ) || !isValidContProfTargetProfile(profile)) {
        return false;
      }

      if (i != 0 && !contProfTargetProfileKeyLess(profiles[i - 1], profile)) {
        return false;
      }
    }

    if (translation.startKind != ContProfStartKind::Bytecode) {
      if (translation.executionCount >
          std::numeric_limits<uint64_t>::max() - entryExecutions) {
        return false;
      }
      entryExecutions += translation.executionCount;
    }
  }

  return entryExecutions != 0;
}

}
