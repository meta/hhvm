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

#include "hphp/runtime/vm/jit/cprof-checkpoint.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include <folly/FileUtil.h>
#include <folly/Range.h>
#include <folly/ScopeGuard.h>
#include <folly/system/ThreadName.h>

#include "hphp/runtime/base/init-fini-node.h"
#include "hphp/runtime/base/program-functions.h"
#include "hphp/runtime/ext/extension-registry.h"
#include "hphp/runtime/vm/jit/cprof-controller.h"
#include "hphp/runtime/vm/jit/cprof-counter.h"
#include "hphp/runtime/vm/jit/cprof-key.h"
#include "hphp/runtime/vm/jit/cprof-serde.h"
#include "hphp/runtime/vm/jit/prof-data.h"
#include "hphp/runtime/vm/repo-file.h"
#include "hphp/runtime/vm/repo-global-data.h"
#include "hphp/runtime/vm/treadmill.h"
#include "hphp/runtime/vm/type-profile.h"
#include "hphp/util/build-info.h"
#include "hphp/util/configs/jit.h"
#include "hphp/util/configs/repo.h"
#include "hphp/util/configs/server.h"
#include "hphp/util/logger.h"
#include "hphp/util/service-data.h"

namespace HPHP::jit::cprof {

namespace {

using EncodedRecordCount = uint32_t;
using EncodedRecordSize = uint32_t;
using EncodedUnitCount = uint32_t;
using EncodedUnitPathSize = uint32_t;

// Must fit within Jumpstart's cprof transport limit.
constexpr size_t kMaxCheckpointBytes = 512U << 20;
constexpr EncodedRecordCount kMaxCheckpointRecords = 100'000;
// Bound per-entry allocations even for batches of tiny or empty payloads.
constexpr uint32_t kMaxCheckpointExtensions = 1024;

auto const s_checkpointRecords =
  ContProfCounter("jit.cprof.checkpoint.records");
auto const s_checkpointBytes =
  ContProfCounter("jit.cprof.checkpoint.bytes");
// All candidate gauges include the valid records omitted by either limit.
auto const s_checkpointCandidateRecords =
  ContProfCounter("jit.cprof.checkpoint.candidate_records");
// Framed section sizes from the last successful write.
auto const s_checkpointRecordBytes =
  ContProfCounter("jit.cprof.checkpoint.record_bytes");
auto const s_checkpointManifestBytes =
  ContProfCounter("jit.cprof.checkpoint.manifest_bytes");
auto const s_checkpointExtensionBytes =
  ContProfCounter("jit.cprof.checkpoint.extension_bytes");
auto const s_checkpointCandidateRecordBytes =
  ContProfCounter("jit.cprof.checkpoint.candidate_record_bytes");
auto const s_checkpointDroppedRecordBytes =
  ContProfCounter("jit.cprof.checkpoint.dropped_record_bytes");
auto const s_checkpointWriteFailures =
  ContProfCounter("jit.cprof.checkpoint.write_failures");
auto const s_checkpointWriteSuccesses =
  ContProfCounter("jit.cprof.checkpoint.write_successes");
// Cumulative record omissions across file-write attempts, not distinct funcs.
auto const s_checkpointRecordLimitSkips =
  ContProfCounter("jit.cprof.checkpoint.record_limit_skips");
auto const s_checkpointInvalidRecordSkips =
  ContProfCounter("jit.cprof.checkpoint.invalid_record_skips");
auto const s_checkpointByteLimitSkips =
  ContProfCounter("jit.cprof.checkpoint.byte_limit_skips");
// Rejected snapshots, including those leaving no room for a valid record.
auto const s_checkpointExtensionSkips =
  ContProfCounter("jit.cprof.checkpoint.extension_skips");

// Snapshot counters count whole batches; gauges describe the last attempt.
auto const s_snapshotAttempts =
  ContProfCounter("jit.cprof.extensions.snapshot_attempts");
auto const s_snapshotFailures =
  ContProfCounter("jit.cprof.extensions.snapshot_failures");
auto const s_snapshotMicros =
  ContProfCounter("jit.cprof.extensions.snapshot_us");
auto const s_snapshotExtensions =
  ContProfCounter("jit.cprof.extensions.snapshot_extensions");
// Payload bytes, excluding envelope framing. Zero on a failed attempt.
auto const s_snapshotBytes =
  ContProfCounter("jit.cprof.extensions.snapshot_bytes");

auto const s_fileIoFailures =
  ContProfCounter("jit.cprof.reader.file_io_failures");
auto const s_filesOversized =
  ContProfCounter("jit.cprof.reader.files_oversized");
// Includes schema mismatches: the checkpoint decoder rejects the whole file.
auto const s_filesInvalid =
  ContProfCounter("jit.cprof.reader.files_invalid");
// Subset of files_invalid with a readable header but a different repo schema.
auto const s_filesSchemaMismatch =
  ContProfCounter("jit.cprof.reader.files_schema_mismatch");
// Invalid extension snapshots skipped while preserving the file's records.
auto const s_readerExtensionSkips =
  ContProfCounter("jit.cprof.reader.extension_skips");

// Start attempts include eligibility exclusions, but exclude calls with an
// already-joinable writer. Failures count invalid directories, thread creation
// failures, and worker failures before the Starting -> Running transition.
auto const s_writerStartAttempts =
  ContProfCounter("jit.cprof.writer.start_attempts");
auto const s_writerStartFailures =
  ContProfCounter("jit.cprof.writer.start_failures");

// Count every scheduled/final flush, including those skipped for an empty cache.
auto const s_writerCheckpointAttempts =
  ContProfCounter("jit.cprof.writer.checkpoint_attempts");
auto const s_writerEmptyCheckpointSkips =
  ContProfCounter("jit.cprof.writer.empty_checkpoint_skips");
auto const s_writerCheckpointExceptions =
  ContProfCounter("jit.cprof.writer.checkpoint_exceptions");

// Eligibility reasons are first-match exclusions counted only by start(),
// never by the per-function contProfActive() checks.
auto const s_writerNotServerMode =
  ContProfCounter("jit.cprof.writer.not_server_mode");
auto const s_writerCaptureDisabled =
  ContProfCounter("jit.cprof.writer.capture_disabled");
auto const s_writerZeroInterval =
  ContProfCounter("jit.cprof.writer.zero_interval");
auto const s_writerDeserializedProfData =
  ContProfCounter("jit.cprof.writer.deserialized_prof_data");

// These identify actual startup failures or an exception escaping the worker's
// main loop, not recoverable errors within a checkpoint attempt.
auto const s_writerInvalidDirectory =
  ContProfCounter("jit.cprof.writer.invalid_directory");
auto const s_writerThreadStartFailure =
  ContProfCounter("jit.cprof.writer.thread_start_failure");
auto const s_writerUnexpectedStop =
  ContProfCounter("jit.cprof.writer.unexpected_stop");

struct CheckpointEncodeStats {
  EncodedRecordCount recordCount{};
  size_t recordBytes{};
  size_t manifestBytes{};
  size_t extensionBytes{};
  size_t candidateRecordBytes{sizeof(EncodedRecordCount)};
  size_t recordLimitSkips{};
  size_t invalidRecordSkips{};
  size_t byteLimitSkips{};
  size_t extensionSkips{};
};

struct RecordFrame {
  const ContProfProfileRecord* record;
  size_t bytes;
  bool keep{false};
};

// Estimate profiled bytecodes per checkpoint byte, favoring functions that
// reached optimization early without ranking solely by request order.
double frameScore(const RecordFrame& frame) {
  __uint128_t work = 0;
  for (auto const& t : frame.record->translations) {
    work += __uint128_t{t.executionCount} * t.regionLength;
  }
  auto const requests = frame.record->header.requestsBeforeOptimize;
  return double(work) / frame.bytes / std::sqrt(1.0 + requests);
}

EncodedRecordCount selectFrames(
  std::vector<RecordFrame>& frames,
  size_t budget,
  CheckpointEncodeStats& stats
) {
  // Sort by descending score, breaking ties by the original key order.
  std::vector<std::pair<double, size_t>> order;
  order.reserve(frames.size());
  for (size_t i = 0; i < frames.size(); ++i) {
    order.emplace_back(-frameScore(frames[i]), i);
  }
  std::sort(order.begin(), order.end());

  EncodedRecordCount kept = 0;
  for (auto const& [_, i] : order) {
    auto& frame = frames[i];
    if (kept == kMaxCheckpointRecords) {
      ++stats.recordLimitSkips;
      continue;
    }
    if (frame.bytes > budget) {
      ++stats.byteLimitSkips;
      continue;
    }
    budget -= frame.bytes;
    frame.keep = true;
    ++kept;
  }
  return kept;
}

struct Writer {
  explicit Writer(size_t maxBytes) : m_maxBytes{maxBytes} {}

  template<class T>
  bool writeValue(T value) {
    static_assert(std::is_unsigned_v<T>);
    return writeBytes(&value, sizeof(value));
  }

  bool writeBytes(const void* data, size_t size) {
    if (size > m_maxBytes - m_bytes.size()) return false;
    if (size != 0) {
      auto const bytes = static_cast<const uint8_t*>(data);
      m_bytes.insert(m_bytes.end(), bytes, bytes + size);
    }
    return true;
  }

  template<class T>
  bool replaceValue(size_t offset, T value) {
    static_assert(std::is_unsigned_v<T>);
    if (offset > m_bytes.size() ||
        sizeof(value) > m_bytes.size() - offset) {
      return false;
    }

    std::memcpy(m_bytes.data() + offset, &value, sizeof(value));
    return true;
  }

  bool writeRecord(const std::vector<uint8_t>& encoded) {
    return writeValue(static_cast<EncodedRecordSize>(encoded.size())) &&
           writeBytes(encoded.data(), encoded.size());
  }

  // Keep the encoded prefix in place. Only selected records past the first
  // overflow need a second serialization, and no second file buffer is needed.
  bool repackRecords(const std::vector<RecordFrame>& frames, size_t prefix) {
    size_t src = sizeof(EncodedRecordCount);
    auto dst = src;
    for (size_t i = 0; i < prefix; ++i) {
      auto const& frame = frames[i];
      assertx(src + frame.bytes <= m_bytes.size());
      if (frame.keep) {
        if (src != dst) {
          std::memmove(m_bytes.data() + dst, m_bytes.data() + src, frame.bytes);
        }
        dst += frame.bytes;
      }
      src += frame.bytes;
    }
    assertx(src == m_bytes.size());
    m_bytes.resize(dst);
    for (size_t i = prefix; i < frames.size(); ++i) {
      if (!frames[i].keep) continue;
      auto const encoded = serializeContProfProfileRecord(*frames[i].record);
      if (!encoded || !writeRecord(*encoded)) return false;
    }
    return true;
  }

  size_t remaining() const { return m_maxBytes - m_bytes.size(); }

  std::vector<uint8_t> takeBytes() && { return std::move(m_bytes); }

private:
  size_t m_maxBytes;
  std::vector<uint8_t> m_bytes;
};

struct Reader {
  explicit Reader(folly::ByteRange bytes)
    : m_data{bytes.data()}
    , m_remaining{bytes.size()} {}

  template<class T>
  bool readValue(T& value) {
    static_assert(std::is_unsigned_v<T>);
    return readBytes(reinterpret_cast<uint8_t*>(&value), sizeof(value));
  }

  bool readBytes(uint8_t* output, size_t size) {
    if (size > m_remaining) return false;

    if (size != 0) {
      std::memcpy(output, m_data, size);
      m_data += size;
      m_remaining -= size;
    }

    return true;
  }

  std::optional<folly::ByteRange> readRange(size_t size) {
    if (size > m_remaining) return std::nullopt;

    auto const result = folly::ByteRange{m_data, size};
    m_data += size;
    m_remaining -= size;
    return result;
  }

  size_t remaining() const { return m_remaining; }

private:
  const uint8_t* m_data;
  size_t m_remaining;
};

std::optional<std::vector<uint8_t>> encodeCheckpointHeader(
  const ContProfCheckpointHeader& header,
  size_t maxBytes
) {
  Writer writer{maxBytes};
  if (!writeProfileMetadata(header.metadata, [&](const void* data, size_t size) {
        return writer.writeBytes(data, size);
      }) ||
      !writer.writeValue(header.recordCount) ||
      !writer.writeValue(header.unitCount) ||
      !writer.writeValue(header.extensionCount) ||
      !writer.writeValue(header.extensionOffset) ||
      !writer.writeValue(header.extensionBytes)) {
    return std::nullopt;
  }
  return std::move(writer).takeBytes();
}

std::optional<ExtensionRegistry::SerializedExtensions>
snapshotExtensionData() noexcept {
  s_snapshotAttempts->increment();
  s_snapshotExtensions->setValue(0);
  s_snapshotBytes->setValue(0);
  auto const start = std::chrono::steady_clock::now();
  SCOPE_EXIT {
    s_snapshotMicros->setValue(
      std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - start
      ).count()
    );
  };

  try {
    auto result = ExtensionRegistry::serialize();
    size_t bytes = 0;
    for (auto const& ext : result) bytes += ext.payload.size();
    s_snapshotExtensions->setValue(result.size());
    s_snapshotBytes->setValue(bytes);
    return result;
  } catch (const std::exception& exception) {
    Logger::Warning("cont-prof extension snapshot failed: %s", exception.what());
  } catch (...) {
    Logger::Warning("cont-prof extension snapshot failed");
  }
  s_snapshotFailures->increment();
  return std::nullopt;
}

// Measure and emit the same framing without buffering another payload copy.
template<class WriteBytes>
bool writeExtensionData(
  const ExtensionRegistry::SerializedExtensions& extensions,
  WriteBytes writeBytes
) {
  auto const writeSize = [&](size_t size) {
    if (size > kMaxCheckpointBytes) return false;
    auto const value = static_cast<uint32_t>(size);
    return writeBytes(&value, sizeof(value));
  };
  if (extensions.size() > kMaxCheckpointExtensions ||
      !writeSize(extensions.size())) {
    return false;
  }
  for (auto const& [name, payload] : extensions) {
    if (name.empty() || name.find('\0') != std::string::npos ||
        !writeSize(name.size()) || !writeBytes(name.data(), name.size()) ||
        !writeSize(payload.size()) || !writeBytes(payload.data(), payload.size())) {
      return false;
    }
  }
  return true;
}

std::optional<std::vector<uint8_t>>
encodeContProfCheckpoint(
  const std::vector<ContProfProfileRecord>& records,
  const std::vector<std::string>& unitPaths,
  const std::optional<ExtensionRegistry::SerializedExtensions>& extensionData,
  const ProfileMetadata& metadata,
  CheckpointEncodeStats& stats
) {
  if (records.empty()) return std::nullopt;

  auto const maxBytes = std::min<size_t>(
    Cfg::Jit::ContProfCheckpointMaxBytes, kMaxCheckpointBytes
  );
  auto paths = unitPaths;
  std::sort(paths.begin(), paths.end());
  paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
  if (paths.size() > maxBytes / sizeof(EncodedUnitPathSize)) {
    return std::nullopt;
  }

  Writer manifest{maxBytes};
  if (!manifest.writeValue(static_cast<EncodedUnitCount>(paths.size()))) {
    return std::nullopt;
  }
  for (auto const& path : paths) {
    if (!isValidContProfUnitPath(path) ||
        sizeof(EncodedUnitPathSize) > manifest.remaining() ||
        path.size() > manifest.remaining() - sizeof(EncodedUnitPathSize)) {
      return std::nullopt;
    }
    if (!manifest.writeValue(static_cast<EncodedUnitPathSize>(path.size())) ||
        !manifest.writeBytes(path.data(), path.size())) {
      return std::nullopt;
    }
  }
  auto const manifestBytes = std::move(manifest).takeBytes();
  ContProfCheckpointHeader header;
  header.metadata = metadata;
  header.unitCount = static_cast<uint32_t>(paths.size());
  auto encodedHeader = encodeCheckpointHeader(header, maxBytes);
  if (!encodedHeader || manifestBytes.size() > maxBytes - encodedHeader->size()) {
    return std::nullopt;
  }
  // Only function records compete for space. Never replace a checkpoint with
  // one missing part of its preload manifest or warmup snapshot.
  auto const available = maxBytes - encodedHeader->size() - manifestBytes.size();
  if (extensionData) {
    auto const measure = [&](const void*, size_t size) {
      if (size > available - header.extensionBytes) return false;
      header.extensionBytes += size;
      return true;
    };
    if (!writeExtensionData(*extensionData, measure) ||
        available - header.extensionBytes < sizeof(EncodedRecordCount)) {
      ++stats.extensionSkips;
      return std::nullopt;
    }
    header.extensionCount = static_cast<uint32_t>(extensionData->size());
  }
  Writer writer{available - header.extensionBytes};
  if (!writer.writeValue(EncodedRecordCount{0})) return std::nullopt;

  auto const budget = writer.remaining();
  std::vector<RecordFrame> frames;
  frames.reserve(records.size());
  EncodedRecordCount recordCount{};
  for (size_t i = 0; i < records.size(); ++i) {
    auto const& record = records[i];
    if (i && !(records[i - 1].header.funcKey < record.header.funcKey)) {
      return std::nullopt;
    }
    auto const encoded = serializeContProfProfileRecord(record);
    if (!encoded) {
      ++stats.invalidRecordSkips;
      continue;
    }
    auto const bytes = sizeof(EncodedRecordSize) + encoded->size();
    stats.candidateRecordBytes += bytes;
    if (bytes > budget) {
      ++stats.byteLimitSkips;
      continue;
    }

    // Stream in key order until either limit is hit, then only measure frames.
    if (recordCount == frames.size() && recordCount < kMaxCheckpointRecords &&
        bytes <= writer.remaining()) {
      if (!writer.writeRecord(*encoded)) return std::nullopt;
      ++recordCount;
    }
    frames.push_back({&record, bytes});
  }

  if (recordCount < frames.size()) {
    auto const kept = selectFrames(frames, budget, stats);
    if (!writer.repackRecords(frames, recordCount)) return std::nullopt;
    recordCount = kept;
  }

  if (!recordCount) {
    if (extensionData && stats.byteLimitSkips) ++stats.extensionSkips;
    return std::nullopt;
  }
  if (!writer.replaceValue(0, recordCount)) return std::nullopt;

  auto bytes = std::move(writer).takeBytes();
  stats.recordCount = recordCount;
  stats.recordBytes = bytes.size();
  stats.manifestBytes = manifestBytes.size();
  stats.extensionBytes = header.extensionBytes;
  auto const offset = encodedHeader->size() + bytes.size() + manifestBytes.size();
  auto const total = offset + header.extensionBytes;
  header.recordCount = recordCount;
  if (extensionData) header.extensionOffset = static_cast<uint32_t>(offset);
  header.metadata.extraDataOffset = total;
  encodedHeader = encodeCheckpointHeader(header, maxBytes);
  if (!encodedHeader) return std::nullopt;
  bytes.reserve(total);
  bytes.insert(bytes.begin(), encodedHeader->begin(), encodedHeader->end());
  bytes.insert(bytes.end(), manifestBytes.begin(), manifestBytes.end());
  if (extensionData) {
    auto const append = [&](const void* data, size_t size) {
      if (size == 0) return true;
      auto const ptr = static_cast<const uint8_t*>(data);
      bytes.insert(bytes.end(), ptr, ptr + size);
      return true;
    };
    if (!writeExtensionData(*extensionData, append)) return std::nullopt;
  }
  assertx(bytes.size() == total);
  return bytes;
}

std::optional<ExtensionRegistry::SerializedExtensions>
readExtensionData(Reader& reader, uint32_t expectedCount) {
  ExtensionRegistry::SerializedExtensions extensions;
  uint32_t count{};
  constexpr auto minExtensionBytes = 2 * sizeof(uint32_t) + 1;
  if (!reader.readValue(count) || count != expectedCount ||
      count > kMaxCheckpointExtensions ||
      count > reader.remaining() / minExtensionBytes) {
    return std::nullopt;
  }

  for (uint32_t i = 0; i < count; ++i) {
    uint32_t nameSize{};
    if (!reader.readValue(nameSize)) return std::nullopt;
    auto const nameBytes = reader.readRange(nameSize);
    if (!nameBytes) return std::nullopt;
    std::string name{nameBytes->begin(), nameBytes->end()};
    if (name.empty() || name.find('\0') != std::string::npos) return std::nullopt;
    uint32_t size{};
    if (!reader.readValue(size)) return std::nullopt;
    auto const payload = reader.readRange(size);
    if (!payload) return std::nullopt;
    extensions.push_back({
      std::move(name),
      std::vector<char>{payload->begin(), payload->end()}
    });
  }
  if (reader.remaining() != 0) return std::nullopt;
  return extensions;
}

}

std::optional<std::vector<uint8_t>>
serializeContProfCheckpoint(
  const std::vector<ContProfProfileRecord>& records,
  const std::vector<std::string>& unitPaths,
  const std::optional<ExtensionRegistry::SerializedExtensions>& extensionData,
  const ProfileMetadata& metadata
) {
  CheckpointEncodeStats stats;
  return encodeContProfCheckpoint(
    records, unitPaths, extensionData, metadata, stats
  );
}

std::optional<ContProfCheckpointHeader>
deserializeContProfCheckpointHeader(folly::ByteRange& encoded) {
  Reader reader{encoded};
  ContProfCheckpointHeader header;
  if (!readProfileMetadata(header.metadata, [&](void* data, size_t size) {
        return reader.readBytes(static_cast<uint8_t*>(data), size);
      }, encoded.size()) ||
      header.metadata.magic != kContProfCheckpointMagic ||
      !reader.readValue(header.recordCount) ||
      !reader.readValue(header.unitCount) ||
      !reader.readValue(header.extensionCount) ||
      !reader.readValue(header.extensionOffset) ||
      !reader.readValue(header.extensionBytes)) {
    return std::nullopt;
  }
  encoded.advance(encoded.size() - reader.remaining());
  return header;
}

std::optional<ContProfCheckpoint>
deserializeContProfCheckpoint(folly::ByteRange encoded) {
  if (encoded.size() > kMaxCheckpointBytes) return std::nullopt;

  auto body = encoded;
  auto decodedHeader = deserializeContProfCheckpointHeader(body);
  if (!decodedHeader || decodedHeader->metadata.repoSchema != repoSchemaId()) {
    return std::nullopt;
  }
  ContProfCheckpoint checkpoint;
  checkpoint.header = std::move(*decodedHeader);
  auto const& header = checkpoint.header;
  Reader reader{body};

  EncodedRecordCount recordCount{};
  if (!reader.readValue(recordCount) || recordCount == 0 ||
      recordCount > kMaxCheckpointRecords ||
      header.recordCount != recordCount) {
    return std::nullopt;
  }

  auto& records = checkpoint.records;
  records.reserve(recordCount);

  for (EncodedRecordCount i = 0; i < recordCount; ++i) {
    EncodedRecordSize recordSize{};
    if (!reader.readValue(recordSize) || recordSize == 0) return std::nullopt;

    auto const frame = reader.readRange(recordSize);
    if (!frame) return std::nullopt;

    auto record = deserializeContProfProfileRecord(*frame);
    if (!record) return std::nullopt;

    if (!records.empty() &&
        !(records.back().header.funcKey < record->header.funcKey)) {
      return std::nullopt;
    }

    records.push_back(std::move(*record));
  }

  // The manifest frame is required, even when empty. Record-only checkpoints
  // do not provide the preload context needed by startup replay.
  EncodedUnitCount unitCount{};
  if (!reader.readValue(unitCount) ||
      unitCount > reader.remaining() / sizeof(EncodedUnitPathSize) ||
      header.unitCount != unitCount) {
    return std::nullopt;
  }
  auto& paths = checkpoint.unitPaths;
  for (EncodedUnitCount i = 0; i < unitCount; ++i) {
    EncodedUnitPathSize pathSize{};
    if (!reader.readValue(pathSize)) return std::nullopt;
    auto const bytes = reader.readRange(pathSize);
    if (!bytes) return std::nullopt;
    std::string path{reinterpret_cast<const char*>(bytes->data()), bytes->size()};
    if (!isValidContProfUnitPath(path) ||
        (!paths.empty() && !(paths.back() < path))) {
      return std::nullopt;
    }
    paths.push_back(std::move(path));
  }

  if (reader.remaining() != 0 || header.extensionCount ||
      header.extensionOffset || header.extensionBytes) {
    if (header.extensionOffset == encoded.size() - reader.remaining() &&
        header.extensionBytes == reader.remaining()) {
      checkpoint.extensionData = readExtensionData(reader, header.extensionCount);
    }
    if (!checkpoint.extensionData) s_readerExtensionSkips->increment();
  }
  return checkpoint;
}

bool writeContProfCheckpointFile(
  const std::string& path,
  const std::vector<ContProfProfileRecord>& records,
  const std::vector<std::string>& unitPaths,
  const std::optional<ExtensionRegistry::SerializedExtensions>& extensionData
) {
  auto onFailure = folly::makeGuard([] {
    s_checkpointWriteFailures->increment();
  });
  if (path.empty()) return false;

  CheckpointEncodeStats stats;
  SCOPE_EXIT {
    s_checkpointRecordLimitSkips->addValue(stats.recordLimitSkips);
    s_checkpointInvalidRecordSkips->addValue(stats.invalidRecordSkips);
    s_checkpointByteLimitSkips->addValue(stats.byteLimitSkips);
    s_checkpointExtensionSkips->addValue(stats.extensionSkips);
  };
  auto const encoded = encodeContProfCheckpoint(
    records, unitPaths, extensionData,
    currentProfileMetadata(
      kContProfCheckpointMagic,
      Cfg::Repo::Authoritative ? RepoFile::globalData().Signature : 0
    ), stats
  );
  if (!encoded) return false;

  auto const contents = folly::StringPiece{
    reinterpret_cast<const char*>(encoded->data()),
    encoded->size()
  };

  if (folly::writeFileAtomicNoThrow(
    path,
    contents,
    folly::WriteFileAtomicOptions{}
  ) != 0) return false;

  s_checkpointRecords->setValue(stats.recordCount);
  s_checkpointBytes->setValue(encoded->size());
  s_checkpointCandidateRecords->setValue(records.size() - stats.invalidRecordSkips);
  s_checkpointRecordBytes->setValue(stats.recordBytes);
  s_checkpointManifestBytes->setValue(stats.manifestBytes);
  s_checkpointExtensionBytes->setValue(stats.extensionBytes);
  s_checkpointCandidateRecordBytes->setValue(stats.candidateRecordBytes);
  s_checkpointDroppedRecordBytes->setValue(
    stats.candidateRecordBytes - stats.recordBytes
  );
  s_checkpointWriteSuccesses->increment();
  onFailure.dismiss();
  return true;
}

std::optional<ContProfCheckpoint>
readContProfCheckpointFile(const std::string& path) {
  // File-read attempts only; standalone byte decoders remain uninstrumented.
  if (path.empty()) {
    s_fileIoFailures->increment();
    return std::nullopt;
  }

  std::vector<uint8_t> encoded;
  if (!folly::readFile(path.c_str(), encoded, kMaxCheckpointBytes + 1)) {
    s_fileIoFailures->increment();
    return std::nullopt;
  }
  if (encoded.size() > kMaxCheckpointBytes) {
    s_filesOversized->increment();
    return std::nullopt;
  }

  auto result = deserializeContProfCheckpoint(
    folly::ByteRange{encoded.data(), encoded.size()}
  );
  if (!result) {
    s_filesInvalid->increment();
    auto bytes = folly::ByteRange{encoded.data(), encoded.size()};
    auto const header = deserializeContProfCheckpointHeader(bytes);
    if (header && header->metadata.repoSchema != repoSchemaId()) {
      s_filesSchemaMismatch->increment();
      Logger::Warning(
        "Ignoring cont-prof checkpoint %s: repo schema mismatch "
        "(expected '%s', got '%s')",
        path.c_str(), repoSchemaId().str().c_str(),
        header->metadata.repoSchema.c_str()
      );
    } else {
      Logger::Warning(
        "Ignoring cont-prof checkpoint %s: invalid %s",
        path.c_str(), header ? "body" : "header"
      );
    }
  }
  return result;
}

namespace {

std::string makeContProfCheckpointPath() {
  auto const& directory = Cfg::Jit::ContProfCheckpointDirectory;
  if (directory.empty()) return {};

  struct stat info{};
  if (::stat(directory.c_str(), &info) != 0 || !S_ISDIR(info.st_mode)) {
    Logger::Warning(
      "Invalid cont-prof checkpoint directory: %s",
      directory.c_str()
    );
    return {};
  }

  return (std::filesystem::path{directory} / kContProfCheckpointFilename).native();
}

enum class CaptureEligibility {
  Eligible,
  NotServerMode,
  CaptureDisabled,
  ZeroInterval,
  DeserializedProfData,
};

CaptureEligibility contProfCaptureEligibility() {
  if (!Cfg::Server::Mode) return CaptureEligibility::NotServerMode;
  if (!Cfg::Jit::ContProfCaptureEnabled) {
    return CaptureEligibility::CaptureDisabled;
  }
  if (Cfg::Jit::ContProfCheckpointIntervalSeconds == 0) {
    return CaptureEligibility::ZeroInterval;
  }
  if (ProfData::wasDeserialized()) {
    return CaptureEligibility::DeserializedProfData;
  }
  return CaptureEligibility::Eligible;
}

struct ContProfCheckpointWriter {
  bool running() const {
    return m_state.load(std::memory_order_acquire) == State::Running;
  }

  void start() {
    if (m_thread.joinable()) return;
    if (!Cfg::Jit::ContProfCaptureEnabled &&
        !s_writerStartAttempts.initialized()) return;

    s_writerStartAttempts->increment();
    switch (contProfCaptureEligibility()) {
      case CaptureEligibility::NotServerMode:
        s_writerNotServerMode->increment();
        return;
      case CaptureEligibility::CaptureDisabled:
        s_writerCaptureDisabled->increment();
        return;
      case CaptureEligibility::ZeroInterval:
        s_writerZeroInterval->increment();
        return;
      case CaptureEligibility::DeserializedProfData:
        s_writerDeserializedProfData->increment();
        return;
      case CaptureEligibility::Eligible:
        break;
    }

    m_path = makeContProfCheckpointPath();
    if (m_path.empty()) {
      s_writerInvalidDirectory->increment();
      s_writerStartFailures->increment();
      return;
    }

    m_stopping = false;
    m_state.store(State::Starting, std::memory_order_release);
    try {
      m_thread = std::thread{[this] { run(); }};
    } catch (const std::exception& exception) {
      m_state.store(State::Stopped, std::memory_order_release);
      s_writerThreadStartFailure->increment();
      s_writerStartFailures->increment();
      Logger::Warning(
        "Failed to start cont-prof checkpoint writer: %s",
        exception.what()
      );
      m_path.clear();
      return;
    }

    auto expected = State::Starting;
    m_state.compare_exchange_strong(
      expected,
      State::Running,
      std::memory_order_acq_rel,
      std::memory_order_acquire
    );
  }

  void stop() {
    if (!m_thread.joinable()) return;

    m_state.store(State::Stopped, std::memory_order_release);

    {
      std::lock_guard<std::mutex> lock{m_shutdownMutex};
      m_stopping = true;
    }

    // Wake the writer instead of waiting out the checkpoint interval.
    m_shutdownCondition.notify_one();
    m_thread.join();
  }

private:
  enum class State : uint8_t {
    Stopped,
    Starting,
    Running,
  };

  void writeCheckpoint() noexcept {
    s_writerCheckpointAttempts->increment();
    try {
      auto const recordCount = numContProfProfileRecords();
      if (recordCount == 0) {
        s_writerEmptyCheckpointSkips->increment();
        return;
      }

      auto const records = [] {
        Treadmill::Session session{Treadmill::SessionKind::ProfData};
        return snapshotContProfProfileRecords();
      }();
      auto const unitPaths = snapshotContProfLoadedUnits();
      auto const extensionData = [] {
        HphpSession session{Treadmill::SessionKind::ProfData};
        return snapshotExtensionData();
      }();
      if (!extensionData) return;

      if (!writeContProfCheckpointFile(m_path, records, unitPaths, extensionData)) {
        Logger::Warning(
          "Failed to write cont-prof checkpoint: %s",
          m_path.c_str()
        );
      }
    } catch (const std::exception& exception) {
      s_writerCheckpointExceptions->increment();
      Logger::Warning(
        "Failed to build cont-prof checkpoint: %s",
        exception.what()
      );
    } catch (...) {
      s_writerCheckpointExceptions->increment();
      Logger::Warning("Failed to build cont-prof checkpoint");
    }
  }

  void run() noexcept {
    bool failed = false;
    try {
      hphp_thread_init();
      SCOPE_EXIT { hphp_thread_exit(); };
      ProfileNonVMThread nonVM;

      folly::setThreadName("cont-prof");

      auto const interval = std::chrono::seconds{
        Cfg::Jit::ContProfCheckpointIntervalSeconds
      };

      std::unique_lock<std::mutex> lock{m_shutdownMutex};

      while (!m_shutdownCondition.wait_for(
        lock,
        interval,
        [this] { return m_stopping; }
      )) {
        lock.unlock();
        writeCheckpoint();
        lock.lock();
      }

      lock.unlock();
      writeCheckpoint();
    } catch (const std::exception& exception) {
      failed = true;
      Logger::Warning(
        "Cont-prof checkpoint writer stopped unexpectedly: %s",
        exception.what()
      );
    } catch (...) {
      failed = true;
      Logger::Warning("Cont-prof checkpoint writer stopped unexpectedly");
    }

    auto const previous = m_state.exchange(
      State::Stopped, std::memory_order_acq_rel
    );
    if (failed) {
      s_writerUnexpectedStop->increment();
      if (previous == State::Starting) s_writerStartFailures->increment();
    }
  }

  std::string m_path;
  std::thread m_thread;
  std::mutex m_shutdownMutex;
  std::condition_variable m_shutdownCondition;
  std::atomic<State> m_state{State::Stopped};
  bool m_stopping{false};
};

ContProfCheckpointWriter& contProfCheckpointWriter() {
  static auto const writer = new ContProfCheckpointWriter;
  return *writer;
}

// Read the actual writer state when exported. Updating a separate gauge from
// start() could overwrite the worker's zero after an early worker exit.
ServiceData::CounterCallback s_writerActive{
  [](ServiceData::CounterMap& counters) {
    if (!s_writerStartAttempts.initialized()) return;
    counters.emplace(
      "jit.cprof.writer.active", contProfCheckpointWriter().running()
    );
  },
  "jit.cprof.writer.active"
};

}

bool contProfActive() {
  return
    contProfCaptureEligibility() == CaptureEligibility::Eligible &&
    contProfCheckpointWriter().running();
}

void startContProfCheckpointWriter() { contProfCheckpointWriter().start(); }

void stopContProfCheckpointWriter() { contProfCheckpointWriter().stop(); }

namespace {

InitFiniNode s_contProfCheckpointInit{
  startContProfCheckpointWriter,
  InitFiniNode::When::ProcessInit,
  "cont-prof checkpoint writer"
};

}

}
