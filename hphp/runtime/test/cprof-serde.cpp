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

#include "hphp/runtime/vm/jit/cprof-serde.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "hphp/runtime/vm/jit/cprof-record.h"
#include "hphp/runtime/vm/jit/target-profile-key.h"
#include "hphp/util/sha1.h"

namespace HPHP::jit::cprof {
namespace {

constexpr auto kInvalidBytecodeOffset =
  static_cast<uint32_t>(std::numeric_limits<int32_t>::max());

ContProfFuncKey exampleKey() {
  ContProfFuncKey key{};
  key.resolutionUnitPath = "src/example.php";
  key.bytecodeUnitHash = SHA1{uint64_t{1}};
  key.functionName = "example";
  return key;
}

void expectFunctionKeyRoundTrip(const ContProfFuncKey& expected) {
  auto const serialized = serializeContProfFuncKey(expected);
  ASSERT_TRUE(serialized);

  auto const deserialized = deserializeContProfFuncKey(
    folly::ByteRange{serialized->data(), serialized->size()}
  );
  ASSERT_TRUE(deserialized);
  EXPECT_EQ(expected, *deserialized);
}

ContProfRecordHeader exampleRecordHeader() {
  ContProfRecordHeader header{};
  header.funcKey = exampleKey();
  header.capturedAtMs = 1'700'000'000'000;
  return header;
}

template<class T>
void appendTargetProfilePayload(std::vector<uint8_t>& payload, T value) {
  static_assert(std::is_unsigned_v<T>);

  auto const bytes = reinterpret_cast<const uint8_t*>(&value);
  payload.insert(payload.end(), bytes, bytes + sizeof(value));
}

ContProfTargetProfile exampleDecRefTargetProfile(
  int32_t bytecodeOffset,
  int32_t profileId,
  uint32_t total,
  uint32_t refcounted,
  uint32_t released,
  uint32_t decremented,
  uint32_t arrayOfUncountedReleaseCount,
  DataType datatype
) {
  std::vector<uint8_t> payload;
  payload.reserve(5 * sizeof(uint32_t) + sizeof(uint8_t));
  appendTargetProfilePayload(payload, total);
  appendTargetProfilePayload(payload, refcounted);
  appendTargetProfilePayload(payload, released);
  appendTargetProfilePayload(payload, decremented);
  appendTargetProfilePayload(payload, arrayOfUncountedReleaseCount);
  appendTargetProfilePayload(payload, static_cast<uint8_t>(datatype));

  return {
    ContProfTargetProfileKind::DecRef,
    bytecodeOffset,
    "DecRefProfile-" + std::to_string(profileId),
    std::move(payload),
  };
}

ContProfProfileTranslation exampleBytecodeTranslation(
  uint32_t bytecodeOffset = 4
) {
  return {
    ContProfStartKind::Bytecode,
    bytecodeOffset,
    3,
    13,
  };
}

ContProfProfileRecord exampleProfileRecord() {
  ContProfProfileRecord record{};
  record.header = exampleRecordHeader();
  record.translations = {
    {
      ContProfStartKind::FuncEntry,
      0,
      2,
      uint64_t{1} << 40,
    },
    {
      ContProfStartKind::FuncEntry,
      1,
      3,
      7,
    },
    {
      ContProfStartKind::NamedParamsFuncEntry,
      0,
      1,
      11,
    },
    exampleBytecodeTranslation(),
  };
  record.translations[0].localTypeGuards = {
    {0, Type::kUncountedInit, DataTypeCountnessInit},
    {2, Type::kArrLike, DataTypeGeneric},
  };
  record.translations[0].localPostConditions = {
    {0, true, Type::kCell},
    {1, true, Type::kInt | Type::kInitNull},
    {2, false, Type::kStr | Type::kInt},
  };
  record.translations.back().localTypeGuards = {
    {1, Type::kObj},
  };
  record.translations.back().incoming = {0, 1, 3};
  record.translations[0].targetProfiles = {
    exampleDecRefTargetProfile(
      4, -1, 9, 4, 1, 2, 0, kInvalidDataType
    ),
    exampleDecRefTargetProfile(
      4, 10'000, 17, 12, 3, 5, 1, KindOfString
    ),
  };
  return record;
}

TEST(ContProfSerde, FunctionKeyRoundTrip) {
  expectFunctionKeyRoundTrip(exampleKey());

  auto key = exampleKey();
  key.bytecodeUnitPath = "src/bytecode.php";
  key.className = "ExampleClass";
  key.closureContextName = "ClosureContext";
  expectFunctionKeyRoundTrip(key);
}

TEST(ContProfSerde, RejectsInvalidFunctionKey) {
  auto key = exampleKey();
  key.bytecodeUnitHash = SHA1{};

  EXPECT_FALSE(serializeContProfFuncKey(key));
}

TEST(ContProfSerde, RejectsMalformedInput) {
  auto const serialized = serializeContProfFuncKey(exampleKey());
  ASSERT_TRUE(serialized);

  for (size_t size = 0; size < serialized->size(); ++size) {
    EXPECT_FALSE(deserializeContProfFuncKey(
      folly::ByteRange{serialized->data(), size}
    ));
  }

  auto trailingByte = *serialized;
  trailingByte.push_back(0);
  EXPECT_FALSE(deserializeContProfFuncKey(
    folly::ByteRange{trailingByte.data(), trailingByte.size()}
  ));

  auto wrongSchema = *serialized;
  auto const schemaOffset = sizeof(size_t);
  ASSERT_GT(wrongSchema.size(), schemaOffset);
  wrongSchema[schemaOffset] ^= 1;
  EXPECT_FALSE(deserializeContProfFuncKey(
    folly::ByteRange{wrongSchema.data(), wrongSchema.size()}
  ));
}

TEST(ContProfSerde, ProfileRecordRoundTrip) {
  auto expected = exampleProfileRecord();
  auto constexpr max = std::numeric_limits<uint32_t>::max();
  expected.ordering = {max, max - 7};
  expected.header.requestsBeforeOptimize = (uint64_t{1} << 42) + 17;
  auto const serialized = serializeContProfProfileRecord(expected);
  ASSERT_TRUE(serialized);

  auto const deserialized = deserializeContProfProfileRecord(
    folly::ByteRange{serialized->data(), serialized->size()}
  );
  ASSERT_TRUE(deserialized);
  EXPECT_EQ(expected, *deserialized);
  EXPECT_EQ((uint64_t{1} << 40) + 7 + 11, deserialized->functionExecutions());
  EXPECT_EQ(1, deserialized->translations[1].numEntryArgs());
  EXPECT_EQ(4, deserialized->translations[3].offset());
}

TEST(ContProfSerde, RejectsInvalidFunctionOrdering) {
  auto const original = exampleProfileRecord();
  auto const key = serializeContProfFuncKey(original.header.funcKey);
  ASSERT_TRUE(key);
  auto const serialized = serializeContProfProfileRecord(original);
  ASSERT_TRUE(serialized);
  auto const orderingOffset = sizeof(uint32_t) + sizeof(size_t) +
    key->size() + sizeof(uint64_t);

  for (size_t field = 0; field < 2; ++field) {
    auto record = original;
    (field == 0 ? record.ordering.size : record.ordering.samples) = 0;
    EXPECT_FALSE(serializeContProfProfileRecord(record));
    auto malformed = *serialized;
    auto const invalid = uint32_t{0};
    std::memcpy(
      malformed.data() + orderingOffset + field * sizeof(uint32_t),
      &invalid, sizeof(invalid)
    );
    EXPECT_FALSE(deserializeContProfProfileRecord(
      folly::ByteRange{malformed.data(), malformed.size()}
    ));
  }
}

TEST(ContProfSerde, PreservesStackState) {
  auto expected = exampleProfileRecord();
  auto& translation = expected.translations.back();
  translation.initialSpOffset = 2;
  translation.stackTypeGuards = {
    {1, Type::kInt}, {2, Type::kUncountedInit, DataTypeCountnessInit},
  };
  translation.stackPostConditions = {
    {1, false, Type::kInt}, {2, true, Type::kCell},
  };
  auto const serialized = serializeContProfProfileRecord(expected);
  ASSERT_TRUE(serialized);
  auto const decoded = deserializeContProfProfileRecord(
    folly::ByteRange{serialized->data(), serialized->size()}
  );
  ASSERT_TRUE(decoded);
  EXPECT_EQ(expected, *decoded);
  for (size_t size = 0; size < serialized->size(); ++size) {
    EXPECT_FALSE(deserializeContProfProfileRecord(
      folly::ByteRange{serialized->data(), size}
    ));
  }
}

TEST(ContProfSerde, PreservesObjectClassGuards) {
  auto expected = exampleProfileRecord();
  auto& translation = expected.translations.back();
  translation.localTypeGuards = {{
    0, Type::kObj, DataTypeSpecific,
    std::make_shared<const ContProfClassGuard>(ContProfClassGuard{
      "src/classes.php", "Example", ContProfClassGuard::Kind::Exact
    }),
  }};
  translation.initialSpOffset = 1;
  translation.stackTypeGuards = {{
    1, Type::kObj, DataTypeSpecific,
    std::make_shared<const ContProfClassGuard>(ContProfClassGuard{
      "/:exceptions.php", "Exception", ContProfClassGuard::Kind::Sub
    }),
  }};
  auto const encoded = serializeContProfProfileRecord(expected);
  ASSERT_TRUE(encoded);
  auto const decoded = deserializeContProfProfileRecord(
    folly::ByteRange{encoded->data(), encoded->size()}
  );
  ASSERT_TRUE(decoded);
  EXPECT_EQ(expected, *decoded);
  for (size_t size = 0; size < encoded->size(); ++size) {
    EXPECT_FALSE(deserializeContProfProfileRecord(
      folly::ByteRange{encoded->data(), size}
    )) << size;
  }
}

TEST(ContProfSerde, RejectsInvalidObjectClassGuards) {
  auto record = exampleProfileRecord();
  auto& guard = record.translations.back().localTypeGuards.front();
  ContProfClassGuard const original{
    "src/classes.php", "Example", ContProfClassGuard::Kind::Exact,
  };
  guard.classGuard = std::make_shared<const ContProfClassGuard>(original);
  ASSERT_TRUE(serializeContProfProfileRecord(record));
  for (auto const& invalid : {
    ContProfClassGuard{"../classes.php", "Example", original.kind},
    ContProfClassGuard{"src/classes.php", "", original.kind},
    ContProfClassGuard{"src/classes.php", std::string{"Ex\0ample", 8}, original.kind},
    ContProfClassGuard{"src/classes.php", "Example", ContProfClassGuard::Kind{0}},
    ContProfClassGuard{"src/classes.php", "Example", ContProfClassGuard::Kind{3}},
  }) {
    guard.classGuard = std::make_shared<const ContProfClassGuard>(invalid);
    EXPECT_FALSE(serializeContProfProfileRecord(record));
  }
  guard.classGuard = std::make_shared<const ContProfClassGuard>(original);
  guard.type = Type::kInt;
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  guard.type = Type::kObj;
  guard.category = DataTypeGeneric;
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  guard.category = DataTypeSpecific;

  // Corrupt the optional tag in an otherwise valid encoded record.
  record.translations = {{ContProfStartKind::FuncEntry, 1, 1, 7}};
  record.translations.front().localTypeGuards = {{0, Type::kObj}};
  auto const key = serializeContProfFuncKey(record.header.funcKey);
  auto encoded = serializeContProfProfileRecord(record);
  ASSERT_TRUE(key);
  ASSERT_TRUE(encoded);
  auto const tagOffset = sizeof(uint32_t) + sizeof(size_t) + key->size() +
    3 * sizeof(uint64_t) + sizeof(size_t) + sizeof(uint8_t) +
    2 * sizeof(uint32_t) + sizeof(uint64_t) + sizeof(size_t) +
    sizeof(uint32_t) + sizeof(Type::bits_t) + sizeof(uint8_t);
  ASSERT_LT(tagOffset, encoded->size());
  (*encoded)[tagOffset] = 3;
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{encoded->data(), encoded->size()}
  ));
}

TEST(ContProfSerde, PreservesTranslationsWithTheSameStart) {
  auto record = exampleProfileRecord();
  auto entry = record.translations.front();
  entry.executionCount = 5;
  entry.localTypeGuards = {{0, Type::kInt}};
  record.translations.insert(record.translations.begin() + 1, entry);
  record.translations.back().incoming = {0, 2, 4};
  auto bytecode = record.translations.back();
  bytecode.executionCount = 3;
  bytecode.incoming = {1};
  record.translations.push_back(bytecode);

  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);
  uint32_t version{};
  std::memcpy(&version, serialized->data(), sizeof(version));
  EXPECT_EQ(10, version);
  auto const decoded = deserializeContProfProfileRecord(
    folly::ByteRange{serialized->data(), serialized->size()}
  );
  ASSERT_TRUE(decoded);
  EXPECT_EQ(record, *decoded);
}

TEST(ContProfSerde, ValidatesSyntheticTargetProfileOwners) {
  for (auto const index : {size_t{0}, size_t{2}, size_t{3}}) {
    for (auto const offset : {
      Offset{-4}, kTargetProfileNamedParamsFuncEntryOffset,
      kTargetProfileFuncEntryOffset, kTargetProfilePrologueOffset, Offset{0},
    }) {
      SCOPED_TRACE(index);
      SCOPED_TRACE(offset);
      auto record = exampleProfileRecord();
      record.translations[index].targetProfiles = {
        exampleDecRefTargetProfile(offset, -1, 9, 4, 1, 2, 0, KindOfString),
      };
      auto const valid = offset == 0 ||
        (index == 0 && offset == kTargetProfileFuncEntryOffset) ||
        (index == 2 && offset == kTargetProfileNamedParamsFuncEntryOffset);
      auto const serialized = serializeContProfProfileRecord(record);
      ASSERT_EQ(valid, serialized.has_value());
      if (!serialized) continue;
      auto const decoded = deserializeContProfProfileRecord(
        folly::ByteRange{serialized->data(), serialized->size()}
      );
      ASSERT_TRUE(decoded);
      EXPECT_EQ(record, *decoded);
    }
  }
}

TEST(ContProfSerde, RejectsInvalidStackState) {
  auto record = exampleProfileRecord();
  auto& translation = record.translations.back();
  translation.initialSpOffset = 1;
  translation.stackTypeGuards = {{1, Type::kInt}};
  translation.stackPostConditions = {{1, true, Type::kCell}};
  ASSERT_TRUE(serializeContProfProfileRecord(record));

  for (auto const index : {uint32_t{0}, uint32_t{2}, uint32_t{1} << 31}) {
    translation.stackTypeGuards[0].stackIndex = index;
    EXPECT_FALSE(serializeContProfProfileRecord(record));
  }
  translation.stackTypeGuards[0].stackIndex = 1;
  translation.stackTypeGuards.push_back(translation.stackTypeGuards[0]);
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  translation.stackTypeGuards.pop_back();
  translation.stackTypeGuards[0].category = DataTypeSpecialized;
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  translation.stackTypeGuards[0].category = DataTypeSpecific;
  for (auto const index : {uint32_t{0}, uint32_t{1} << 31}) {
    translation.stackPostConditions[0].stackIndex = index;
    EXPECT_FALSE(serializeContProfProfileRecord(record));
  }
  translation.stackPostConditions[0].stackIndex = 1;
  translation.stackPostConditions[0].changed = false;
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  translation.stackPostConditions.clear();
  translation.initialSpOffset = uint32_t{1} << 31;
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  translation.initialSpOffset = 1;
  record.translations.front().initialSpOffset = 1;
  EXPECT_FALSE(serializeContProfProfileRecord(record));
}

TEST(ContProfSerde, RejectsLegacyAndUnknownRecordLayoutsWithSameSchema) {
  ContProfProfileRecord record{};
  record.header = exampleRecordHeader();
  record.translations = {{ContProfStartKind::FuncEntry, 0, 1, 7}};
  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);
  for (size_t size = 0; size < sizeof(uint32_t); ++size) {
    EXPECT_FALSE(deserializeContProfProfileRecord(
      folly::ByteRange{serialized->data(), size}
    ));
  }
  auto unknown = *serialized;
  uint32_t const unknownVersion = std::numeric_limits<uint32_t>::max();
  std::memcpy(unknown.data(), &unknownVersion, sizeof(unknownVersion));
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{unknown.data(), unknown.size()}
  ));
  for (uint32_t const previousVersion : {1, 2, 3, 4, 5, 6, 7, 8, 9}) {
    auto previousLayout = *serialized;
    std::memcpy(previousLayout.data(), &previousVersion, sizeof(previousVersion));
    EXPECT_FALSE(deserializeContProfProfileRecord(
      folly::ByteRange{previousLayout.data(), previousLayout.size()}
    ));
  }

  // Reconstruct the unversioned layout with the same function key and schema.
  auto legacy = *serialized;
  legacy.resize(legacy.size() - sizeof(size_t)); // callers
  auto const tail = legacy.end() - sizeof(size_t); // prologues
  legacy.erase(tail - sizeof(uint32_t) - 2 * sizeof(size_t), tail);
  auto const key = serializeContProfFuncKey(record.header.funcKey);
  ASSERT_TRUE(key);
  auto const orderingOffset = sizeof(uint32_t) + sizeof(size_t) +
    key->size() + sizeof(uint64_t);
  legacy.erase(
    legacy.begin() + orderingOffset,
    legacy.begin() + orderingOffset + 2 * sizeof(uint64_t)
  );
  legacy.erase(legacy.begin(), legacy.begin() + sizeof(uint32_t));
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{legacy.data(), legacy.size()}
  ));
}

TEST(ContProfSerde, PreservesAsyncResumeStarts) {
  auto record = exampleProfileRecord();
  auto resumed = exampleBytecodeTranslation();
  resumed.startKind = ContProfStartKind::AsyncBytecode;
  resumed.executionCount = 1'000'000;
  resumed.initialSpOffset = 1;
  resumed.stackTypeGuards = {{1, Type::kInt}};
  resumed.stackPostConditions = {{1, true, Type::kCell}};
  resumed.incoming = {4};
  record.translations.push_back(resumed);

  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);
  auto const decoded = deserializeContProfProfileRecord(
    folly::ByteRange{serialized->data(), serialized->size()}
  );
  ASSERT_TRUE(decoded);
  EXPECT_EQ(record, *decoded);
  EXPECT_EQ(exampleProfileRecord().functionExecutions(),
            decoded->functionExecutions());
  // A hot resumed loop does not make a record usable without a function entry.
  record.translations = {resumed};
  record.translations.front().incoming = {0};
  EXPECT_FALSE(serializeContProfProfileRecord(record));
}

TEST(ContProfSerde, PreservesProloguesAndAssemblySizes) {
  auto expected = exampleProfileRecord();
  expected.translations.front().asmSize = 4096;
  expected.translations.back().asmSize = 48;
  expected.prologues = {
    {0, 0, 0}, {1, uint64_t{1} << 40, 64}, {2, 3, 32},
  };
  auto const serialized = serializeContProfProfileRecord(expected);
  ASSERT_TRUE(serialized);
  auto const deserialized = deserializeContProfProfileRecord(
    folly::ByteRange{serialized->data(), serialized->size()}
  );
  ASSERT_TRUE(deserialized);
  EXPECT_EQ(expected, *deserialized);
  EXPECT_EQ(exampleProfileRecord().functionExecutions(),
            deserialized->functionExecutions());

  constexpr auto prologueSize =
    2 * sizeof(uint32_t) + sizeof(uint64_t) + sizeof(size_t);
  auto const prologuesOffset =
    serialized->size() - sizeof(size_t) - expected.prologues.size() * prologueSize;
  for (size_t size = prologuesOffset; size < serialized->size();
       ++size) {
    EXPECT_FALSE(deserializeContProfProfileRecord(
      folly::ByteRange{serialized->data(), size}
    ));
  }
}

TEST(ContProfSerde, PreservesPrologueTargetProfiles) {
  auto record = exampleProfileRecord();
  auto const profile = exampleDecRefTargetProfile(
    kTargetProfilePrologueOffset, -1, 9, 4, 1, 2, 0, KindOfString
  );
  record.prologues = {{0, 7, 16, {profile}}, {1, 11, 32, {profile}}};
  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);
  auto const decoded = deserializeContProfProfileRecord(
    folly::ByteRange{serialized->data(), serialized->size()}
  );
  ASSERT_TRUE(decoded);
  EXPECT_EQ(record, *decoded);
  for (size_t size = 0; size < serialized->size(); ++size) {
    EXPECT_FALSE(deserializeContProfProfileRecord(
      folly::ByteRange{serialized->data(), size}
    ));
  }
  for (auto const offset : {
    Offset{-4}, kTargetProfileFuncEntryOffset,
    kTargetProfileNamedParamsFuncEntryOffset, Offset{0},
  }) {
    record.prologues[0].targetProfiles[0].bytecodeOffset = offset;
    EXPECT_FALSE(serializeContProfProfileRecord(record));
  }
  record.prologues[0].targetProfiles = {profile, profile};
  EXPECT_FALSE(serializeContProfProfileRecord(record));
}

TEST(ContProfSerde, RejectsInvalidPrologueMetadata) {
  auto record = exampleProfileRecord();
  record.prologues = {{0, 1, 48}, {0, 2, 64}};
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  record.prologues = {{1, 1, 48}, {0, 2, 64}};
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  record.prologues = {{0, uint64_t{1} << 63, 48}};
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record.prologues = {{0, 0, 48}, {1, 2, 64}};
  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);
  constexpr auto prologueSize =
    2 * sizeof(uint32_t) + sizeof(uint64_t) + sizeof(size_t);
  auto const prologuesOffset =
    serialized->size() - sizeof(size_t) - 2 * prologueSize;
  auto invalid = *serialized;
  auto const tooMany = std::numeric_limits<size_t>::max();
  std::memcpy(invalid.data() + prologuesOffset - sizeof(size_t),
              &tooMany, sizeof(tooMany));
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalid.data(), invalid.size()}
  ));

  invalid = *serialized;
  uint32_t const duplicateArgs = 0;
  std::memcpy(invalid.data() + prologuesOffset + prologueSize,
              &duplicateArgs, sizeof(duplicateArgs));
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalid.data(), invalid.size()}
  ));

  invalid = *serialized;
  auto const overflow = uint64_t{1} << 63;
  std::memcpy(invalid.data() + prologuesOffset + sizeof(uint32_t),
              &overflow, sizeof(overflow));
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalid.data(), invalid.size()}
  ));
}

TEST(ContProfSerde, PreservesCallerWeights) {
  auto expected = exampleProfileRecord();
  auto callerKey = exampleKey();
  callerKey.functionName = "caller";
  expected.callers = {{callerKey, std::numeric_limits<uint64_t>::max()}};
  auto const serialized = serializeContProfProfileRecord(expected);
  ASSERT_TRUE(serialized);
  auto const deserialized = deserializeContProfProfileRecord(
    folly::ByteRange{serialized->data(), serialized->size()}
  );
  ASSERT_TRUE(deserialized);
  EXPECT_EQ(expected, *deserialized);
}

TEST(ContProfSerde, RejectsInvalidCallerWeights) {
  auto record = exampleProfileRecord();
  auto key = exampleKey();
  record.callers = {{key, 0}};
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  record.callers = {{key, 1}, {key, 2}};
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  record.callers.back().funcKey.functionName = "earlier";
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  record.callers = {{key, 1}};
  record.callers[0].funcKey.functionName.clear();
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record.callers = {{key, 7}};
  auto const serialized = serializeContProfProfileRecord(record);
  auto const encodedKey = serializeContProfFuncKey(key);
  ASSERT_TRUE(serialized);
  ASSERT_TRUE(encodedKey);
  auto const countOffset = serialized->size() - sizeof(uint64_t);
  auto const keyOffset = countOffset - encodedKey->size();
  auto const callersOffset = keyOffset - 2 * sizeof(size_t);
  for (size_t size = callersOffset; size < serialized->size(); ++size) {
    EXPECT_FALSE(deserializeContProfProfileRecord(
      folly::ByteRange{serialized->data(), size}
    ));
  }
  auto invalid = *serialized;
  uint64_t const zero = 0;
  std::memcpy(invalid.data() + countOffset, &zero, sizeof(zero));
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalid.data(), invalid.size()}
  ));
  invalid = *serialized;
  auto const tooMany = std::numeric_limits<size_t>::max();
  std::memcpy(invalid.data() + callersOffset, &tooMany, sizeof(tooMany));
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalid.data(), invalid.size()}
  ));
  invalid = *serialized;
  std::memcpy(invalid.data() + callersOffset + sizeof(size_t),
              &tooMany, sizeof(tooMany));
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalid.data(), invalid.size()}
  ));
  invalid = *serialized;
  invalid[keyOffset + sizeof(size_t)] ^= 1;
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalid.data(), invalid.size()}
  ));
}

TEST(ContProfSerde, PreservesDecRefPayloadAndName) {
  auto expected = exampleProfileRecord();
  expected.translations[0].targetProfiles = {
    exampleDecRefTargetProfile(
      4, -1, 0, 0, 0, 0, 0, kExtraInvalidDataType
    ),
    exampleDecRefTargetProfile(
      4, 10'000, 17, 12, 3, 5, 1, KindOfString
    ),
  };
  expected.translations[0].targetProfiles[1].name = "DecRefProfile-010000";
  auto const serialized = serializeContProfProfileRecord(expected);
  ASSERT_TRUE(serialized);

  auto const deserialized = deserializeContProfProfileRecord(
    folly::ByteRange{serialized->data(), serialized->size()}
  );
  ASSERT_TRUE(deserialized);
  EXPECT_EQ(expected, *deserialized);
}

TEST(ContProfSerde, RejectsTruncatedOrTrailingDecRefPayload) {
  auto const profile = exampleDecRefTargetProfile(
    4, -1, 9, 4, 1, 2, 0, KindOfString
  );

  for (size_t size = 0; size < profile.payload.size(); ++size) {
    auto truncated = profile;
    truncated.payload.resize(size);
    EXPECT_FALSE(isValidContProfTargetProfile(truncated)) << size;
  }

  auto trailingByte = profile;
  trailingByte.payload.push_back(0);
  EXPECT_FALSE(isValidContProfTargetProfile(trailingByte));
}

TEST(ContProfSerde, ProfileTranslationWireFormat) {
  auto record = exampleProfileRecord();
  for (auto& translation : record.translations) {
    translation.targetProfiles.clear();
  }
  auto const funcKey = serializeContProfFuncKey(record.header.funcKey);
  ASSERT_TRUE(funcKey);
  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);

  // Check field widths and order, including nonempty optional data.
  std::vector<uint8_t> expected;
  auto const append = [&](auto value) {
    auto const offset = expected.size();
    expected.resize(offset + sizeof(value));
    std::memcpy(expected.data() + offset, &value, sizeof(value));
  };
  auto const appendTranslation = [&](uint8_t kind, uint32_t start,
                                    uint32_t length, uint64_t count) {
    append(kind);
    append(start);
    append(length);
    append(count);
  };
  appendTranslation(1, 0, 2, uint64_t{1} << 40);
  append(size_t{2}); // local type guards
  append(uint32_t{0});
  append(Type::kUncountedInit);
  append(static_cast<uint8_t>(DataTypeCountnessInit));
  append(uint8_t{0}); // no class guard
  append(uint32_t{2});
  append(Type::kArrLike);
  append(static_cast<uint8_t>(DataTypeGeneric));
  append(uint8_t{0}); // no class guard
  append(size_t{0}); // incoming translations
  append(size_t{3}); // local postconditions
  append(uint32_t{0});
  append(uint8_t{1});
  append(Type::kCell);
  append(uint32_t{1});
  append(uint8_t{1});
  append(Type::kInt | Type::kInitNull);
  append(uint32_t{2});
  append(uint8_t{0});
  append(Type::kStr | Type::kInt);
  append(size_t{0}); // target profiles
  append(uint32_t{0}); // assembly size
  append(uint32_t{0}); // initial stack depth
  append(size_t{0}); // stack guards
  append(size_t{0}); // stack postconditions
  appendTranslation(1, 1, 3, 7);
  append(size_t{0}); // local type guards
  append(size_t{0}); // incoming translations
  append(size_t{0}); // local postconditions
  append(size_t{0}); // target profiles
  append(uint32_t{0}); // assembly size
  append(uint32_t{0}); // initial stack depth
  append(size_t{0}); // stack guards
  append(size_t{0}); // stack postconditions
  appendTranslation(2, 0, 1, 11);
  append(size_t{0}); // local type guards
  append(size_t{0}); // incoming translations
  append(size_t{0}); // local postconditions
  append(size_t{0}); // target profiles
  append(uint32_t{0}); // assembly size
  append(uint32_t{0}); // initial stack depth
  append(size_t{0}); // stack guards
  append(size_t{0}); // stack postconditions
  appendTranslation(3, 4, 3, 13);
  append(size_t{1}); // local type guards
  append(uint32_t{1});
  append(Type::kObj);
  append(static_cast<uint8_t>(DataTypeSpecific));
  append(uint8_t{0}); // no class guard
  append(size_t{3}); // incoming translations
  append(uint32_t{0});
  append(uint32_t{1});
  append(uint32_t{3});
  append(size_t{0}); // local postconditions
  append(size_t{0}); // target profiles
  append(uint32_t{0}); // assembly size
  append(uint32_t{0}); // initial stack depth
  append(size_t{0}); // stack guards
  append(size_t{0}); // stack postconditions
  append(size_t{0}); // prologues
  append(size_t{0}); // callers

  auto const translationsOffset = sizeof(uint32_t) + sizeof(size_t) +
    funcKey->size() +
    3 * sizeof(uint64_t) + sizeof(size_t);
  ASSERT_EQ(translationsOffset + expected.size(), serialized->size());
  std::vector<uint8_t> const actual{
    serialized->begin() + translationsOffset, serialized->end()
  };
  EXPECT_EQ(expected, actual);
}

TEST(ContProfSerde, RejectsInvalidProfileRecord) {
  auto record = exampleProfileRecord();
  record.header.capturedAtMs = 0;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations.clear();
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].startKind = static_cast<ContProfStartKind>(0xff);
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].regionLength = 0;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].executionCount = 0;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[2].offsetOrNumEntryArgs = 1;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations.back().offsetOrNumEntryArgs = 0;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations.back().offsetOrNumEntryArgs = kInvalidBytecodeOffset - 1;
  EXPECT_TRUE(serializeContProfProfileRecord(record));

  record.translations.back().offsetOrNumEntryArgs = kInvalidBytecodeOffset;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations.back().incoming = {
    static_cast<uint32_t>(record.translations.size()),
  };
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations.back().incoming = {0, 0};
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations.back().incoming = {1, 0};
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations.front().incoming = {0};
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].localPostConditions[0].changed = false;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].localPostConditions[1].type = Type::kBottom;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].localPostConditions[1].type = Type::kPtr;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].localPostConditions[1].localId =
    record.translations[0].localPostConditions[0].localId;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  std::swap(
    record.translations[0].localPostConditions[0],
    record.translations[0].localPostConditions[1]
  );
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations = {exampleBytecodeTranslation()};
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations.push_back(exampleBytecodeTranslation(3));
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].localTypeGuards[0].type = Type::kBottom;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].localTypeGuards[1].localId =
    record.translations[0].localTypeGuards[0].localId;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  std::swap(
    record.translations[0].localTypeGuards[0],
    record.translations[0].localTypeGuards[1]
  );
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].targetProfiles[0].bytecodeOffset = -1;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].targetProfiles[0].name = "DecRefProfile-2147483648";
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].targetProfiles[0].name = "OtherProfile-1";
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].targetProfiles[0].name = "DecRefProfile--2";
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].targetProfiles[0].payload.pop_back();
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  record.translations[0].targetProfiles[1].name =
    record.translations[0].targetProfiles[0].name;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  record = exampleProfileRecord();
  std::swap(
    record.translations[0].targetProfiles[0],
    record.translations[0].targetProfiles[1]
  );
  EXPECT_FALSE(serializeContProfProfileRecord(record));
  // Three individually valid counts overflow uint64_t to int64Max - 2.
  auto const int64Max = static_cast<uint64_t>(
    std::numeric_limits<int64_t>::max()
  );
  record = exampleProfileRecord();
  record.translations = {
    {ContProfStartKind::FuncEntry, 0, 1, int64Max},
    {ContProfStartKind::FuncEntry, 1, 1, int64Max},
    {ContProfStartKind::FuncEntry, 2, 1, int64Max},
  };
  EXPECT_FALSE(serializeContProfProfileRecord(record));
}

TEST(ContProfRecord, CanonicalTranslationOrder) {
  auto record = exampleProfileRecord();
  EXPECT_TRUE(record.hasCanonicalTranslationOrder());

  std::swap(record.translations[0], record.translations[1]);
  EXPECT_FALSE(record.hasCanonicalTranslationOrder());

  record = exampleProfileRecord();
  record.translations.insert(
    record.translations.begin() + 1,
    record.translations[0]
  );
  EXPECT_TRUE(record.hasCanonicalTranslationOrder());
  EXPECT_TRUE(serializeContProfProfileRecord(record));
}

TEST(ContProfSerde, RejectsMalformedProfileRecord) {
  auto const record = exampleProfileRecord();
  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);

  for (size_t size = 0; size < serialized->size(); ++size) {
    EXPECT_FALSE(deserializeContProfProfileRecord(
      folly::ByteRange{serialized->data(), size}
    ));
  }

  auto trailingByte = *serialized;
  trailingByte.push_back(0);
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{trailingByte.data(), trailingByte.size()}
  ));

  using EncodedFuncKeySize = size_t;
  using EncodedCapturedAt = uint64_t;

  auto corruptFuncKey = *serialized;
  auto const funcKeyOffset =
    sizeof(uint32_t) + sizeof(EncodedFuncKeySize) + sizeof(size_t);
  ASSERT_LT(funcKeyOffset, corruptFuncKey.size());
  corruptFuncKey[funcKeyOffset] ^= 1;
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{corruptFuncKey.data(), corruptFuncKey.size()}
  ));

  auto const funcKey = serializeContProfFuncKey(record.header.funcKey);
  ASSERT_TRUE(funcKey);

  auto invalidTranslationCount = *serialized;
  auto const translationCountOffset =
    sizeof(uint32_t) + sizeof(EncodedFuncKeySize) + funcKey->size() +
    sizeof(EncodedCapturedAt) + 2 * sizeof(uint64_t);
  auto const translationCount = std::numeric_limits<size_t>::max();
  ASSERT_LE(
    translationCountOffset + sizeof(translationCount),
    invalidTranslationCount.size()
  );
  std::memcpy(
    invalidTranslationCount.data() + translationCountOffset,
    &translationCount,
    sizeof(translationCount)
  );
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{
      invalidTranslationCount.data(),
      invalidTranslationCount.size()
    }
  ));
}

TEST(ContProfSerde, RejectsUnsupportedGuardTypesAndCategories) {
  auto record = exampleProfileRecord();
  auto& guard = record.translations.front().localTypeGuards.front();
  guard.type = Type::kPtr;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  guard.type = Type::kInt | Type::kBool;
  guard.category = DataTypeSpecific;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  guard.type = Type::kInt | Type::kStr;
  guard.category = DataTypeCountnessInit;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  guard.category = DataTypeGeneric;
  EXPECT_FALSE(serializeContProfProfileRecord(record));

  guard.type = Type::kObj;
  guard.category = DataTypeSpecialized;
  EXPECT_FALSE(serializeContProfProfileRecord(record));
}

TEST(ContProfSerde, RejectsMalformedLocalTypeGuards) {
  auto const record = exampleProfileRecord();
  auto const encodedFuncKey = serializeContProfFuncKey(record.header.funcKey);
  ASSERT_TRUE(encodedFuncKey);

  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);

  constexpr size_t encodedFuncKeyLengthSize = sizeof(uint32_t) + sizeof(size_t);
  constexpr size_t recordMetadataSize = 3 * sizeof(uint64_t);
  constexpr size_t translationCountSize = sizeof(size_t);
  constexpr size_t guardCountOffset =
    sizeof(uint8_t) +
    sizeof(uint32_t) +
    sizeof(uint32_t) +
    sizeof(uint64_t);

  auto const firstTranslation = encodedFuncKeyLengthSize +
    encodedFuncKey->size() +
    recordMetadataSize +
    translationCountSize;
  auto const guardCountPosition =
    firstTranslation + guardCountOffset;
  auto const firstGuardTypePosition =
    guardCountPosition +
    sizeof(size_t) +
    sizeof(uint32_t);

  ASSERT_LT(firstGuardTypePosition, serialized->size());

  auto invalidType = *serialized;
  auto const bottom = Type::kBottom;
  std::memcpy(invalidType.data() + firstGuardTypePosition, &bottom, sizeof(bottom));
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalidType.data(), invalidType.size()}
  ));

  auto invalidCategory = *serialized;
  invalidCategory[firstGuardTypePosition + sizeof(Type::bits_t)] = 0xff;
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalidCategory.data(), invalidCategory.size()}
  ));

  auto invalidCount = *serialized;
  auto const tooManyGuards = std::numeric_limits<size_t>::max();
  std::memcpy(
    invalidCount.data() + guardCountPosition,
    &tooManyGuards,
    sizeof(tooManyGuards)
  );
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalidCount.data(), invalidCount.size()}
  ));
}

TEST(ContProfSerde, RejectsMalformedIncomingTopology) {
  auto const record = exampleProfileRecord();
  auto const encodedFuncKey = serializeContProfFuncKey(record.header.funcKey);
  ASSERT_TRUE(encodedFuncKey);

  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);

  constexpr size_t encodedFuncKeyLengthSize = sizeof(uint32_t) + sizeof(size_t);
  constexpr size_t recordMetadataSize = 3 * sizeof(uint64_t);
  constexpr size_t translationCountSize = sizeof(size_t);
  constexpr size_t guardCountOffset =
    sizeof(uint8_t) +
    sizeof(uint32_t) +
    sizeof(uint32_t) +
    sizeof(uint64_t);
  constexpr size_t encodedGuardSize =
    sizeof(uint32_t) + sizeof(Type::bits_t) + sizeof(uint8_t);

  auto const firstTranslation = encodedFuncKeyLengthSize +
    encodedFuncKey->size() +
    recordMetadataSize +
    translationCountSize;
  auto const incomingCountPosition =
    firstTranslation +
    guardCountOffset +
    sizeof(size_t) +
    record.translations.front().localTypeGuards.size() *
      encodedGuardSize;

  ASSERT_LE(
    incomingCountPosition + sizeof(size_t),
    serialized->size()
  );

  auto invalidCount = *serialized;
  auto const tooManyIncoming = std::numeric_limits<size_t>::max();
  std::memcpy(
    invalidCount.data() + incomingCountPosition,
    &tooManyIncoming,
    sizeof(tooManyIncoming)
  );
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalidCount.data(), invalidCount.size()}
  ));
}

TEST(ContProfSerde, RejectsMalformedLocalPostConditions) {
  auto const record = exampleProfileRecord();
  auto const encodedFuncKey = serializeContProfFuncKey(record.header.funcKey);
  ASSERT_TRUE(encodedFuncKey);

  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);

  constexpr size_t encodedFuncKeyLengthSize = sizeof(uint32_t) + sizeof(size_t);
  constexpr size_t recordMetadataSize = 3 * sizeof(uint64_t);
  constexpr size_t translationCountSize = sizeof(size_t);
  constexpr size_t guardCountOffset =
    sizeof(uint8_t) +
    sizeof(uint32_t) +
    sizeof(uint32_t) +
    sizeof(uint64_t);
  constexpr size_t encodedGuardSize =
    sizeof(uint32_t) + sizeof(Type::bits_t) + sizeof(uint8_t);

  auto const firstTranslation = encodedFuncKeyLengthSize +
    encodedFuncKey->size() +
    recordMetadataSize +
    translationCountSize;
  auto const incomingCountPosition =
    firstTranslation +
    guardCountOffset +
    sizeof(size_t) +
    record.translations.front().localTypeGuards.size() *
      encodedGuardSize;
  auto const postCountPosition =
    incomingCountPosition +
    sizeof(size_t) +
    record.translations.front().incoming.size() * sizeof(uint32_t);
  auto const firstPost = postCountPosition + sizeof(size_t);
  auto const firstChanged = firstPost + sizeof(uint32_t);
  auto const firstType = firstChanged + sizeof(uint8_t);

  ASSERT_LT(firstType, serialized->size());

  auto invalidCount = *serialized;
  auto const tooManyPosts = std::numeric_limits<size_t>::max();
  std::memcpy(
    invalidCount.data() + postCountPosition,
    &tooManyPosts,
    sizeof(tooManyPosts)
  );
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalidCount.data(), invalidCount.size()}
  ));

  auto invalidChanged = *serialized;
  invalidChanged[firstChanged] = 2;
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalidChanged.data(), invalidChanged.size()}
  ));

  auto invalidType = *serialized;
  auto const bottom = Type::kBottom;
  std::memcpy(invalidType.data() + firstType, &bottom, sizeof(bottom));
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalidType.data(), invalidType.size()}
  ));
}

TEST(ContProfSerde, RejectsMalformedTargetProfiles) {
  auto const record = exampleProfileRecord();
  auto const encodedFuncKey = serializeContProfFuncKey(record.header.funcKey);
  ASSERT_TRUE(encodedFuncKey);

  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);

  constexpr size_t encodedFuncKeyLengthSize = sizeof(uint32_t) + sizeof(size_t);
  constexpr size_t recordMetadataSize = 3 * sizeof(uint64_t);
  constexpr size_t translationCountSize = sizeof(size_t);
  constexpr size_t guardCountOffset =
    sizeof(uint8_t) +
    sizeof(uint32_t) +
    sizeof(uint32_t) +
    sizeof(uint64_t);
  constexpr size_t encodedGuardSize =
    sizeof(uint32_t) + sizeof(Type::bits_t) + sizeof(uint8_t);
  constexpr size_t encodedPostConditionSize =
    sizeof(uint32_t) +
    sizeof(uint8_t) +
    sizeof(Type::bits_t);

  auto const firstTranslation = encodedFuncKeyLengthSize +
    encodedFuncKey->size() +
    recordMetadataSize +
    translationCountSize;
  auto const incomingCountPosition =
    firstTranslation +
    guardCountOffset +
    sizeof(size_t) +
    record.translations.front().localTypeGuards.size() *
      encodedGuardSize;
  auto const postConditionCountPosition =
    incomingCountPosition +
    sizeof(size_t) +
    record.translations.front().incoming.size() * sizeof(uint32_t);
  auto const targetProfileCountPosition =
    postConditionCountPosition +
    sizeof(size_t) +
    record.translations.front().localPostConditions.size() *
      encodedPostConditionSize;

  auto invalidCount = *serialized;
  auto const tooManyProfiles = std::numeric_limits<size_t>::max();
  std::memcpy(
    invalidCount.data() + targetProfileCountPosition,
    &tooManyProfiles,
    sizeof(tooManyProfiles)
  );
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalidCount.data(), invalidCount.size()}
  ));

  auto const firstProfile = targetProfileCountPosition + sizeof(size_t);
  auto const firstNameSize =
    firstProfile +
    sizeof(uint8_t) +
    sizeof(uint32_t);
  auto const firstName = firstNameSize + sizeof(size_t);
  auto const firstPayloadSize =
    firstName + record.translations[0].targetProfiles[0].name.size();
  ASSERT_LE(firstPayloadSize + sizeof(size_t), serialized->size());

  auto invalidKind = *serialized;
  invalidKind[firstProfile] = std::numeric_limits<uint8_t>::max();
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalidKind.data(), invalidKind.size()}
  ));

  auto invalidOffset = *serialized;
  auto const negativeOffset = uint32_t{1} << 31;
  std::memcpy(
    invalidOffset.data() + firstProfile + sizeof(uint8_t),
    &negativeOffset,
    sizeof(negativeOffset)
  );
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalidOffset.data(), invalidOffset.size()}
  ));

  auto invalidPayloadSize = *serialized;
  auto const tooManyPayloadBytes = std::numeric_limits<size_t>::max();
  std::memcpy(
    invalidPayloadSize.data() + firstPayloadSize,
    &tooManyPayloadBytes,
    sizeof(tooManyPayloadBytes)
  );
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{
      invalidPayloadSize.data(),
      invalidPayloadSize.size(),
    }
  ));
}

TEST(ContProfSerde, RejectsMalformedTranslationStart) {
  ContProfProfileRecord record{};
  record.header = exampleRecordHeader();
  record.translations = {
    {ContProfStartKind::FuncEntry, 0, 1, 1},
    exampleBytecodeTranslation(),
  };

  auto const encodedFuncKey = serializeContProfFuncKey(record.header.funcKey);
  ASSERT_TRUE(encodedFuncKey);

  auto const serialized = serializeContProfProfileRecord(record);
  ASSERT_TRUE(serialized);

  constexpr size_t encodedFuncKeyLengthSize = sizeof(uint32_t) + sizeof(size_t);
  constexpr size_t recordMetadataSize = 3 * sizeof(uint64_t);
  constexpr size_t translationCountSize = sizeof(size_t);
  constexpr size_t startKindSize = sizeof(uint8_t);
  constexpr size_t startSize = sizeof(uint32_t);
  constexpr size_t regionLengthSize = sizeof(uint32_t);
  constexpr size_t executionCountSize = sizeof(uint64_t);
  constexpr size_t localTypeGuardCountSize = sizeof(size_t);
  constexpr size_t incomingCountSize = sizeof(size_t);
  constexpr size_t localPostConditionCountSize = sizeof(size_t);
  constexpr size_t targetProfileCountSize = sizeof(size_t);
  constexpr size_t asmSizeSize = sizeof(uint32_t);
  constexpr size_t encodedTranslationSize =
    startKindSize +
    startSize +
    regionLengthSize +
    executionCountSize +
    localTypeGuardCountSize +
    incomingCountSize +
    localPostConditionCountSize +
    targetProfileCountSize +
    asmSizeSize +
    sizeof(uint32_t) + // initial stack depth
    2 * sizeof(size_t); // stack guards and postconditions

  auto const firstTranslation = encodedFuncKeyLengthSize +
    encodedFuncKey->size() +
    recordMetadataSize +
    translationCountSize;
  auto const bytecodeTranslation = firstTranslation + encodedTranslationSize;
  auto const bytecodeOffsetPosition = bytecodeTranslation + startKindSize;

  ASSERT_LE(bytecodeOffsetPosition + sizeof(uint32_t), serialized->size());

  auto unknownStartKind = *serialized;
  unknownStartKind[bytecodeTranslation] = 0xff;
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{unknownStartKind.data(), unknownStartKind.size()}
  ));

  auto invalidNamedEntry = *serialized;
  invalidNamedEntry[bytecodeTranslation] =
    static_cast<uint8_t>(ContProfStartKind::NamedParamsFuncEntry);
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{invalidNamedEntry.data(), invalidNamedEntry.size()}
  ));

  auto invalidBytecodeOffset = *serialized;
  std::memcpy(
    invalidBytecodeOffset.data() + bytecodeOffsetPosition,
    &kInvalidBytecodeOffset,
    sizeof(kInvalidBytecodeOffset)
  );
  EXPECT_FALSE(deserializeContProfProfileRecord(
    folly::ByteRange{
      invalidBytecodeOffset.data(),
      invalidBytecodeOffset.size(),
    }
  ));
}

}
}
