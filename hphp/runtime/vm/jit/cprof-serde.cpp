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

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "hphp/util/build-info.h"

namespace HPHP::jit::cprof {

namespace {

// Format version for external readers.
constexpr uint32_t kRecordLayoutVersion = 9;

using EncodedStartKind = uint8_t;
using EncodedStartValue = uint32_t;
using EncodedRegionLength = uint32_t;
using EncodedExecutionCount = uint64_t;
using EncodedAsmSize = uint32_t;
using EncodedStackOffset = uint32_t;
using EncodedPrologueCount = size_t;
using EncodedPrologueArgs = uint32_t;
using EncodedGuardCount = size_t;
using EncodedLocalId = uint32_t;
using EncodedGuardType = Type::bits_t;
using EncodedGuardCategory = uint8_t;
using EncodedClassGuardKind = uint8_t;
using EncodedIncomingCount = size_t;
using EncodedIncomingIndex = uint32_t;
using EncodedPostConditionCount = size_t;
using EncodedPostConditionLocalId = uint32_t;
using EncodedPostConditionChanged = uint8_t;
using EncodedPostConditionType = Type::bits_t;
using EncodedTargetProfileCount = size_t;
using EncodedTargetProfileKind = uint8_t;
// Preserve the signed site offset's representation through the unsigned writer.
using EncodedTargetProfileOffset = uint32_t;
using EncodedTargetProfilePayloadSize = size_t;

constexpr size_t kMinEncodedTargetProfileSize =
  sizeof(EncodedTargetProfileKind) +
  sizeof(EncodedTargetProfileOffset) +
  sizeof(size_t) +
  sizeof(EncodedTargetProfilePayloadSize);
constexpr size_t kEncodedIncomingIndexSize = sizeof(EncodedIncomingIndex);
constexpr size_t kMinEncodedLocalTypeGuardSize =
  sizeof(EncodedLocalId) +
  sizeof(EncodedGuardType) +
  sizeof(EncodedGuardCategory) +
  sizeof(EncodedClassGuardKind);

constexpr size_t kEncodedLocalPostConditionSize =
  sizeof(EncodedPostConditionLocalId) +
  sizeof(EncodedPostConditionChanged) +
  sizeof(EncodedPostConditionType);

constexpr size_t kMinEncodedProfileTranslationSize =
  sizeof(EncodedStartKind) +
  sizeof(EncodedStartValue) +
  sizeof(EncodedRegionLength) +
  sizeof(EncodedExecutionCount) +
  sizeof(EncodedGuardCount) +
  sizeof(EncodedIncomingCount) +
  sizeof(EncodedPostConditionCount) +
  sizeof(EncodedTargetProfileCount) +
  sizeof(EncodedAsmSize) +
  sizeof(EncodedStackOffset) +
  sizeof(EncodedGuardCount) +
  sizeof(EncodedPostConditionCount);
constexpr size_t kMinEncodedPrologueSize =
  sizeof(EncodedPrologueArgs) +
  sizeof(EncodedExecutionCount) +
  sizeof(EncodedAsmSize) +
  sizeof(EncodedTargetProfileCount);
constexpr size_t kMinEncodedCallerSize = sizeof(size_t) + sizeof(uint64_t);
using EncodedSHA1 = std::array<uint32_t, SHA1::kQNumWords>;
static_assert(sizeof(EncodedSHA1) == SHA1::kStrLen / 2);

EncodedSHA1 encodeSHA1(const SHA1& hash) {
  EncodedSHA1 encoded{};
  hash.nbo(encoded.data());
  return encoded;
}

struct Writer {
  void writeByte(uint8_t value) { writeBytes(&value, sizeof(value)); }

  template<class T>
  void writeValue(T value) {
    static_assert(std::is_unsigned_v<T>);
    writeBytes(&value, sizeof(value));
  }

  void writeBytes(const void* data, size_t size) {
    if (size != 0) {
      auto const bytes = static_cast<const uint8_t*>(data);
      m_bytes.insert(m_bytes.end(), bytes, bytes + size);
    }
  }

  void writeString(folly::StringPiece value) {
    writeValue(value.size());
    writeBytes(value.data(), value.size());
  }

  void writeOptionalString(const std::optional<std::string>& value) {
    writeByte(value ? 1 : 0);
    if (value) writeString(folly::StringPiece{*value});
  }

  std::vector<uint8_t> takeBytes() && { return std::move(m_bytes); }

private:
  std::vector<uint8_t> m_bytes;
};

struct Reader {
  explicit Reader(folly::ByteRange bytes)
    : m_data{bytes.data()}
    , m_remaining{bytes.size()} {}

  bool readByte(uint8_t& value) { return readBytes(&value, sizeof(value)); }

  template<class T>
  bool readValue(T& value) {
    static_assert(std::is_unsigned_v<T>);
    return readBytes(&value, sizeof(value));
  }

  bool readBytes(void* output, size_t size) {
    if (size > m_remaining) return false;

    if (size != 0) {
      std::memcpy(output, m_data, size);
      m_data += size;
      m_remaining -= size;
    }

    return true;
  }

  bool readString(std::string& value) {
    size_t size{};
    if (!readValue(size) || size > m_remaining) return false;

    value.resize(size);
    return readBytes(value.data(), size);
  }

  bool readOptionalString(std::optional<std::string>& value) {
    uint8_t present{};
    if (!readByte(present) || present > 1) return false;

    if (!present) {
      value.reset();
      return true;
    }

    std::string decoded;
    if (!readString(decoded)) return false;
    value = std::move(decoded);
    return true;
  }

  size_t remaining() const { return m_remaining; }

private:
  const uint8_t* m_data;
  size_t m_remaining;
};

void writeClassGuard(
  Writer& writer,
  const std::shared_ptr<const ContProfClassGuard>& guard
) {
  writer.writeByte(guard ? static_cast<EncodedClassGuardKind>(guard->kind) : 0);
  if (!guard) return;
  writer.writeString(guard->unitPath);
  writer.writeString(guard->className);
}

bool readClassGuard(
  Reader& reader,
  std::shared_ptr<const ContProfClassGuard>& guard
) {
  EncodedClassGuardKind kind{};
  if (!reader.readByte(kind)) return false;
  if (!kind) {
    guard.reset();
    return true;
  }
  if (kind != static_cast<EncodedClassGuardKind>(ContProfClassGuard::Kind::Exact) &&
      kind != static_cast<EncodedClassGuardKind>(ContProfClassGuard::Kind::Sub)) {
    return false;
  }
  ContProfClassGuard decoded;
  decoded.kind = static_cast<ContProfClassGuard::Kind>(kind);
  if (!reader.readString(decoded.unitPath) ||
      !reader.readString(decoded.className)) {
    return false;
  }
  guard = std::make_shared<const ContProfClassGuard>(std::move(decoded));
  return true;
}

void writeTargetProfiles(
  Writer& writer,
  const std::vector<ContProfTargetProfile>& profiles
) {
  writer.writeValue(profiles.size());
  for (auto const& profile : profiles) {
    writer.writeByte(static_cast<EncodedTargetProfileKind>(profile.kind));
    writer.writeValue(
      std::bit_cast<EncodedTargetProfileOffset>(profile.bytecodeOffset)
    );
    writer.writeString(profile.name);
    writer.writeValue(profile.payload.size());
    writer.writeBytes(profile.payload.data(), profile.payload.size());
  }
}

bool readTargetProfiles(
  Reader& reader,
  std::vector<ContProfTargetProfile>& profiles
) {
  EncodedTargetProfileCount count{};
  if (!reader.readValue(count) ||
      count > reader.remaining() / kMinEncodedTargetProfileSize) {
    return false;
  }
  profiles.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    ContProfTargetProfile profile{};
    EncodedTargetProfileKind kind{};
    EncodedTargetProfileOffset offset{};
    EncodedTargetProfilePayloadSize payloadSize{};
    if (!reader.readByte(kind) || !reader.readValue(offset) ||
        !reader.readString(profile.name) || !reader.readValue(payloadSize) ||
        payloadSize > reader.remaining()) {
      return false;
    }
    profile.bytecodeOffset = std::bit_cast<int32_t>(offset);
    profile.kind = static_cast<ContProfTargetProfileKind>(kind);
    profile.payload.resize(payloadSize);
    if (!reader.readBytes(profile.payload.data(), profile.payload.size())) {
      return false;
    }
    profiles.push_back(std::move(profile));
  }
  return true;
}

}

std::optional<std::vector<uint8_t>>
serializeContProfFuncKey(const ContProfFuncKey& key) {
  if (!isValidContProfFuncKey(key)) return std::nullopt;

  auto const encodedBytecodeUnitHash = encodeSHA1(key.bytecodeUnitHash);

  Writer writer;
  writer.writeString(repoSchemaId());
  writer.writeString(key.resolutionUnitPath);
  writer.writeOptionalString(key.bytecodeUnitPath);
  writer.writeBytes(
    encodedBytecodeUnitHash.data(),
    sizeof(encodedBytecodeUnitHash)
  );
  writer.writeString(key.functionName);
  writer.writeOptionalString(key.className);
  writer.writeOptionalString(key.closureContextName);

  return std::move(writer).takeBytes();
}

std::optional<ContProfFuncKey>
deserializeContProfFuncKey(folly::ByteRange encoded) {
  Reader reader{encoded};

  std::string schema;
  if (!reader.readString(schema) || schema != repoSchemaId()) {
    return std::nullopt;
  }

  ContProfFuncKey key{};
  EncodedSHA1 encodedBytecodeUnitHash{};

  if (!reader.readString(key.resolutionUnitPath) ||
      !reader.readOptionalString(key.bytecodeUnitPath) ||
      !reader.readBytes(encodedBytecodeUnitHash.data(),
                        sizeof(encodedBytecodeUnitHash)) ||
      !reader.readString(key.functionName) ||
      !reader.readOptionalString(key.className) ||
      !reader.readOptionalString(key.closureContextName) ||
      reader.remaining() != 0) {
    return std::nullopt;
  }

  key.bytecodeUnitHash = SHA1{
    encodedBytecodeUnitHash.data(),
    sizeof(encodedBytecodeUnitHash)
  };
  if (!isValidContProfFuncKey(key)) return std::nullopt;

  return key;
}

std::optional<std::vector<uint8_t>>
serializeContProfProfileRecord(const ContProfProfileRecord& record) {
  if (!isValidContProfProfileRecord(record)) return std::nullopt;

  auto const funcKey = serializeContProfFuncKey(record.header.funcKey);
  if (!funcKey) return std::nullopt;

  Writer writer;
  writer.writeValue(kRecordLayoutVersion);
  writer.writeValue(funcKey->size());
  writer.writeBytes(funcKey->data(), funcKey->size());
  writer.writeValue(record.header.capturedAtMs);
  writer.writeValue(uint64_t{record.ordering.size});
  writer.writeValue(uint64_t{record.ordering.samples});
  writer.writeValue(record.translations.size());

  for (auto const& translation : record.translations) {
    writer.writeValue(static_cast<EncodedStartKind>(translation.startKind));
    writer.writeValue(translation.offsetOrNumEntryArgs);
    writer.writeValue(translation.regionLength);
    writer.writeValue(translation.executionCount);
    writer.writeValue(translation.localTypeGuards.size());

    for (auto const& guard : translation.localTypeGuards) {
      writer.writeValue(guard.localId);
      writer.writeBytes(&guard.type, sizeof(guard.type));
      writer.writeByte(static_cast<EncodedGuardCategory>(guard.category));
      writeClassGuard(writer, guard.classGuard);
    }

    writer.writeValue(translation.incoming.size());

    for (auto const predecessor : translation.incoming) {
      writer.writeValue(predecessor);
    }

    writer.writeValue(translation.localPostConditions.size());

    for (auto const& post : translation.localPostConditions) {
      writer.writeValue(post.localId);
      writer.writeByte(post.changed ? 1 : 0);
      writer.writeBytes(&post.type, sizeof(post.type));
    }

    writeTargetProfiles(writer, translation.targetProfiles);
    writer.writeValue(translation.asmSize);
    writer.writeValue(translation.initialSpOffset);
    writer.writeValue(translation.stackTypeGuards.size());
    for (auto const& guard : translation.stackTypeGuards) {
      writer.writeValue(guard.stackIndex);
      writer.writeBytes(&guard.type, sizeof(guard.type));
      writer.writeByte(static_cast<EncodedGuardCategory>(guard.category));
      writeClassGuard(writer, guard.classGuard);
    }
    writer.writeValue(translation.stackPostConditions.size());
    for (auto const& post : translation.stackPostConditions) {
      writer.writeValue(post.stackIndex);
      writer.writeByte(post.changed ? 1 : 0);
      writer.writeBytes(&post.type, sizeof(post.type));
    }
  }

  writer.writeValue(record.prologues.size());
  for (auto const& prologue : record.prologues) {
    writer.writeValue(prologue.numArgs);
    writer.writeValue(prologue.executionCount);
    writer.writeValue(prologue.asmSize);
    writeTargetProfiles(writer, prologue.targetProfiles);
  }

  writer.writeValue(record.callers.size());
  for (auto const& caller : record.callers) {
    auto const key = serializeContProfFuncKey(caller.funcKey);
    if (!key) return std::nullopt;
    writer.writeValue(key->size());
    writer.writeBytes(key->data(), key->size());
    writer.writeValue(caller.count);
  }

  return std::move(writer).takeBytes();
}

std::optional<ContProfProfileRecord>
deserializeContProfProfileRecord(folly::ByteRange encoded) {
  Reader reader{encoded};

  uint32_t layoutVersion{};
  if (!reader.readValue(layoutVersion) ||
      layoutVersion != kRecordLayoutVersion) {
    return std::nullopt;
  }

  size_t funcKeySize{};
  if (!reader.readValue(funcKeySize) || funcKeySize == 0 ||
      funcKeySize > reader.remaining()) {
    return std::nullopt;
  }

  std::vector<uint8_t> funcKeyBytes(funcKeySize);
  if (!reader.readBytes(funcKeyBytes.data(), funcKeyBytes.size())) {
    return std::nullopt;
  }

  auto funcKey = deserializeContProfFuncKey(
    folly::ByteRange{funcKeyBytes.data(), funcKeyBytes.size()}
  );
  if (!funcKey) return std::nullopt;

  ContProfProfileRecord record{};
  record.header.funcKey = std::move(*funcKey);

  uint64_t orderingSize{};
  uint64_t orderingSamples{};
  size_t translationCount{};
  if (!reader.readValue(record.header.capturedAtMs) ||
      !reader.readValue(orderingSize) ||
      !reader.readValue(orderingSamples) ||
      orderingSize > std::numeric_limits<uint32_t>::max() ||
      orderingSamples > std::numeric_limits<uint32_t>::max() ||
      !reader.readValue(translationCount) || translationCount == 0 ||
      translationCount >
          reader.remaining() / kMinEncodedProfileTranslationSize) {
    return std::nullopt;
  }

  record.ordering = {
    static_cast<uint32_t>(orderingSize), static_cast<uint32_t>(orderingSamples)
  };
  record.translations.reserve(translationCount);

  for (size_t i = 0; i < translationCount; ++i) {
    ContProfProfileTranslation translation{};
    EncodedStartKind startKind{};
    EncodedGuardCount guardCount{};
    EncodedIncomingCount incomingCount{};
    EncodedPostConditionCount postConditionCount{};

    if (!reader.readValue(startKind) ||
        !reader.readValue(translation.offsetOrNumEntryArgs) ||
        !reader.readValue(translation.regionLength) ||
        !reader.readValue(translation.executionCount) ||
        !reader.readValue(guardCount) ||
        guardCount > reader.remaining() / kMinEncodedLocalTypeGuardSize) {
      return std::nullopt;
    }

    translation.startKind = static_cast<ContProfStartKind>(startKind);

    translation.localTypeGuards.reserve(guardCount);
    for (size_t j = 0; j < guardCount; ++j) {
      EncodedLocalId localId{};
      EncodedGuardType encodedType{};
      EncodedGuardCategory category{};
      std::shared_ptr<const ContProfClassGuard> classGuard;

      if (!reader.readValue(localId) ||
          !reader.readBytes(&encodedType, sizeof(encodedType)) ||
          !reader.readByte(category) || !readClassGuard(reader, classGuard)) {
        return std::nullopt;
      }

      translation.localTypeGuards.push_back({
        localId, encodedType, static_cast<DataTypeCategory>(category),
        std::move(classGuard)
      });
    }

    if (!reader.readValue(incomingCount) ||
        incomingCount > reader.remaining() / kEncodedIncomingIndexSize) {
      return std::nullopt;
    }

    translation.incoming.reserve(incomingCount);
    for (size_t j = 0; j < incomingCount; ++j) {
      EncodedIncomingIndex predecessor{};
      if (!reader.readValue(predecessor)) {
        return std::nullopt;
      }

      translation.incoming.push_back(predecessor);
    }

    if (!reader.readValue(postConditionCount) ||
        postConditionCount >
            reader.remaining() / kEncodedLocalPostConditionSize) {
      return std::nullopt;
    }

    translation.localPostConditions.reserve(postConditionCount);
    for (size_t j = 0; j < postConditionCount; ++j) {
      EncodedPostConditionLocalId localId{};
      EncodedPostConditionChanged changed{};
      EncodedPostConditionType encodedType{};

      if (!reader.readValue(localId) || !reader.readByte(changed) ||
          changed > 1 || !reader.readBytes(&encodedType, sizeof(encodedType))) {
        return std::nullopt;
      }

      translation.localPostConditions.push_back({
        localId, changed != 0, encodedType
      });
    }

    if (!readTargetProfiles(reader, translation.targetProfiles)) {
      return std::nullopt;
    }

    if (!reader.readValue(translation.asmSize) ||
        !reader.readValue(translation.initialSpOffset) ||
        !reader.readValue(guardCount) ||
        guardCount > reader.remaining() / kMinEncodedLocalTypeGuardSize) {
      return std::nullopt;
    }
    translation.stackTypeGuards.reserve(guardCount);
    for (size_t j = 0; j < guardCount; ++j) {
      EncodedStackOffset stackIndex{};
      EncodedGuardType encodedType{};
      EncodedGuardCategory category{};
      std::shared_ptr<const ContProfClassGuard> classGuard;
      if (!reader.readValue(stackIndex) ||
          !reader.readBytes(&encodedType, sizeof(encodedType)) ||
          !reader.readByte(category) || !readClassGuard(reader, classGuard)) {
        return std::nullopt;
      }
      translation.stackTypeGuards.push_back({
        stackIndex, encodedType, static_cast<DataTypeCategory>(category),
        std::move(classGuard)
      });
    }
    if (!reader.readValue(postConditionCount) ||
        postConditionCount >
          reader.remaining() / kEncodedLocalPostConditionSize) {
      return std::nullopt;
    }
    translation.stackPostConditions.reserve(postConditionCount);
    for (size_t j = 0; j < postConditionCount; ++j) {
      EncodedStackOffset stackIndex{};
      EncodedPostConditionChanged changed{};
      EncodedPostConditionType encodedType{};
      if (!reader.readValue(stackIndex) || !reader.readByte(changed) ||
          changed > 1 || !reader.readBytes(&encodedType, sizeof(encodedType))) {
        return std::nullopt;
      }
      translation.stackPostConditions.push_back({
        stackIndex, changed != 0, encodedType
      });
    }
    record.translations.push_back(std::move(translation));
  }

  EncodedPrologueCount prologueCount{};
  if (!reader.readValue(prologueCount) ||
      prologueCount > reader.remaining() / kMinEncodedPrologueSize) {
    return std::nullopt;
  }
  record.prologues.reserve(prologueCount);
  for (size_t i = 0; i < prologueCount; ++i) {
    ContProfProfilePrologue prologue{};
    if (!reader.readValue(prologue.numArgs) ||
        !reader.readValue(prologue.executionCount) ||
        !reader.readValue(prologue.asmSize) ||
        !readTargetProfiles(reader, prologue.targetProfiles)) {
      return std::nullopt;
    }
    record.prologues.push_back(std::move(prologue));
  }

  size_t callerCount{};
  if (!reader.readValue(callerCount) ||
      callerCount > reader.remaining() / kMinEncodedCallerSize) {
    return std::nullopt;
  }
  record.callers.reserve(callerCount);
  for (size_t i = 0; i < callerCount; ++i) {
    size_t keySize{};
    if (!reader.readValue(keySize) || keySize == 0 ||
        keySize > reader.remaining()) {
      return std::nullopt;
    }
    std::vector<uint8_t> keyBytes(keySize);
    if (!reader.readBytes(keyBytes.data(), keyBytes.size())) return std::nullopt;
    auto key = deserializeContProfFuncKey(
      folly::ByteRange{keyBytes.data(), keyBytes.size()}
    );
    uint64_t count{};
    if (!key || !reader.readValue(count)) return std::nullopt;
    record.callers.push_back({std::move(*key), count});
  }

  if (reader.remaining() != 0 || !isValidContProfProfileRecord(record)) {
    return std::nullopt;
  }

  return record;
}

}
