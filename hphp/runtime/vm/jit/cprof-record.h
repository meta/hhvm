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

#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "hphp/runtime/base/datatype.h"
#include "hphp/runtime/vm/jit/cprof-key.h"
#include "hphp/runtime/vm/jit/func-order.h"
#include "hphp/runtime/vm/jit/type.h"

namespace HPHP::jit::cprof {

struct ContProfRecordHeader {
  ContProfFuncKey funcKey{};
  uint64_t capturedAtMs{0};
  // Completed standard requests in the original process when optimization
  // was requested, before any async queue delay. Zero is the first request.
  uint64_t requestsBeforeOptimize{0};

  bool operator==(const ContProfRecordHeader&) const = default;
};

enum class ContProfStartKind : uint8_t {
  FuncEntry = 1,
  NamedParamsFuncEntry = 2,
  // A single-block ResumeMode::None region.
  Bytecode = 3,
  // A single-block ResumeMode::Async region in an ordinary async function.
  AsyncBytecode = 4,
};

// A speculative input check against the current class, not a saved layout fact.
struct ContProfClassGuard {
  enum class Kind : uint8_t { Exact = 1, Sub = 2 };

  std::string unitPath;
  std::string className;
  Kind kind{Kind::Exact};

  bool operator==(const ContProfClassGuard&) const = default;
};

struct ContProfLocalTypeGuard {
  uint32_t localId{0};
  // Basic cell-type bits, with the category used by guard relaxation.
  Type::bits_t type{Type::kBottom};
  DataTypeCategory category{DataTypeSpecific};
  // Optional runtime class check; type/category remain the portable fallback.
  std::shared_ptr<const ContProfClassGuard> classGuard{};

  bool operator==(const ContProfLocalTypeGuard& other) const {
    return localId == other.localId && type == other.type &&
      category == other.category &&
      ((!classGuard && !other.classGuard) ||
       (classGuard && other.classGuard && *classGuard == *other.classGuard));
  }
};

struct ContProfLocalPostCondition {
  uint32_t localId{0};
  // Whether the local may have been overwritten, rather than just refined.
  bool changed{false};
  // Basic cell-type bits only: no constants or process-local specializations.
  Type::bits_t type{Type::kCell};

  bool operator==(const ContProfLocalPostCondition&) const = default;
};

struct ContProfStackTypeGuard {
  // Absolute SBInvOffset: positive distance below the evaluation-stack base.
  uint32_t stackIndex{0};
  Type::bits_t type{Type::kBottom};
  DataTypeCategory category{DataTypeSpecific};
  std::shared_ptr<const ContProfClassGuard> classGuard{};

  bool operator==(const ContProfStackTypeGuard& other) const {
    return stackIndex == other.stackIndex && type == other.type &&
      category == other.category &&
      ((!classGuard && !other.classGuard) ||
       (classGuard && other.classGuard && *classGuard == *other.classGuard));
  }
};

struct ContProfStackPostCondition {
  uint32_t stackIndex{0};
  bool changed{false};
  // Basic cell-type bits, as for local postconditions.
  Type::bits_t type{Type::kCell};

  bool operator==(const ContProfStackPostCondition&) const = default;
};

enum class ContProfTargetProfileKind : uint8_t {
  DecRef = 1,
  COW = 2,
  CoeffectFunParam = 3,
  IncRef = 4,
  IsTypeStruct = 5,
  ArrayAccess = 6,
  ClsCns = 7,
  Switch = 8,
  Type = 9,
  ArrayIter = 10,
  CallTarget = 11,
  Meth = 12,
};

/* Serialized target-profile payload at a bytecode or synthetic site. */
struct ContProfTargetProfile {
  ContProfTargetProfileKind kind{ContProfTargetProfileKind::DecRef};
  int32_t bytecodeOffset{0};
  std::string name;
  std::vector<uint8_t> payload;

  bool operator==(const ContProfTargetProfile&) const = default;
};

bool isValidContProfTargetProfile(const ContProfTargetProfile& profile);

/* Whether a site can belong to a translation with this start kind. */
bool isValidContProfTargetProfileSite(ContProfStartKind, int32_t offset);

/* Order by identity, excluding payload. */
inline bool contProfTargetProfileKeyLess(
    const ContProfTargetProfile& lhs,
    const ContProfTargetProfile& rhs) {
  return std::tie(lhs.bytecodeOffset, lhs.kind, lhs.name) <
    std::tie(rhs.bytecodeOffset, rhs.kind, rhs.name);
}

struct ContProfProfileTranslation {
  ContProfStartKind startKind{ContProfStartKind::FuncEntry};
  // Shared payload, like SrcKey: bytecode offset or FuncEntry argument count.
  // NamedParamsFuncEntry uses zero; use accessors for kind-specific reads.
  uint32_t offsetOrNumEntryArgs{0};
  // Instruction count, including the synthetic function entry when present.
  uint32_t regionLength{0};
  uint64_t executionCount{0};
  // Sorted by local ID, with at most one guard per local.
  std::vector<ContProfLocalTypeGuard> localTypeGuards;
  // Sorted, unique predecessor indices into this record's translations.
  std::vector<uint32_t> incoming;
  std::vector<ContProfLocalPostCondition> localPostConditions;
  // Strictly ordered by (bytecodeOffset, kind, name).
  std::vector<ContProfTargetProfile> targetProfiles;
  uint32_t asmSize{0};
  // Nonnegative SBInvOffset; function entries always start at depth zero.
  uint32_t initialSpOffset{0};
  // Strictly ordered by absolute stack index. Guards refer to live inputs;
  // postconditions may also describe slots popped by this region.
  std::vector<ContProfStackTypeGuard> stackTypeGuards;
  std::vector<ContProfStackPostCondition> stackPostConditions;

  bool anyFuncEntry() const {
    return startKind == ContProfStartKind::FuncEntry ||
      startKind == ContProfStartKind::NamedParamsFuncEntry;
  }

  bool isBytecode() const {
    return startKind == ContProfStartKind::Bytecode ||
      startKind == ContProfStartKind::AsyncBytecode;
  }

  // Valid only for bytecode starts, including AsyncBytecode.
  uint32_t offset() const;
  // Valid only for FuncEntry starts, not NamedParamsFuncEntry.
  uint32_t numEntryArgs() const;

  auto startKey() const {
    return std::pair{startKind, offsetOrNumEntryArgs};
  }

  bool operator==(const ContProfProfileTranslation&) const = default;
};

struct ContProfProfilePrologue {
  // Normalized argument bucket, including the excess-arguments bucket.
  uint32_t numArgs{0};
  uint64_t executionCount{0};
  uint32_t asmSize{0};
  // Strictly ordered by (kind, name), at the synthetic prologue site.
  std::vector<ContProfTargetProfile> targetProfiles;

  bool operator==(const ContProfProfilePrologue&) const = default;
};

struct ContProfCaller {
  ContProfFuncKey funcKey{};
  // Sum of translation executions per caller occurrence, frozen at callee
  // capture. This is an estimated call count.
  uint64_t count{0};

  bool operator==(const ContProfCaller&) const = default;
};

struct ContProfProfileRecord {
  ContProfRecordHeader header{};
  // Ordered by start key; each element retains a separate profiling identity.
  std::vector<ContProfProfileTranslation> translations;
  // Strictly ordered by numArgs; absent buckets use on-demand prologues.
  std::vector<ContProfProfilePrologue> prologues;
  // Strictly ordered by caller FuncKey; the callee is header.funcKey.
  std::vector<ContProfCaller> callers;
  // Includes profiling translations omitted from replay.
  FuncOrder::FunctionProfile ordering{1, 1};

  // Sum entry counts only; mid-function counts can include loop iterations.
  uint64_t functionExecutions() const;
  bool hasCanonicalTranslationOrder() const;

  bool operator==(const ContProfProfileRecord&) const = default;
};

/* Validate the record's structural and canonical-ordering invariants. */
bool isValidContProfProfileRecord(const ContProfProfileRecord&);

}
