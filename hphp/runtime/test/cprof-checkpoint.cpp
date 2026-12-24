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
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <folly/ScopeGuard.h>
#include <folly/testing/TestUtil.h>
#include <gtest/gtest.h>

#include "hphp/runtime/base/array-data.h"
#include "hphp/runtime/base/program-functions.h"
#include "hphp/runtime/ext/apc/ext_apc.h"
#include "hphp/runtime/ext/extension-registry.h"
#include "hphp/runtime/vm/jit/cprof-consume.h"
#include "hphp/runtime/vm/jit/cprof-controller.h"
#include "hphp/runtime/vm/jit/cprof-reader.h"
#include "hphp/runtime/vm/jit/cprof-serde.h"
#include "hphp/runtime/vm/treadmill.h"
#include "hphp/runtime/vm/type-profile.h"
#include "hphp/util/blob-encoder.h"
#include "hphp/util/build-info.h"
#include "hphp/util/configs/jit.h"
#include "hphp/util/configs/server.h"
#include "hphp/util/service-data.h"

namespace HPHP {
Variant HHVM_FUNCTION(apc_delete, const Variant& key);
}

namespace HPHP::jit::cprof {
namespace {

ContProfProfileRecord makeRecord(
  std::string name,
  uint8_t identity,
  uint64_t executionCount
) {
  ContProfProfileRecord record{};
  record.header.funcKey.resolutionUnitPath = "src/" + name + ".php";
  record.header.funcKey.bytecodeUnitHash =
    SHA1{static_cast<uint64_t>(identity)};
  record.header.funcKey.functionName = std::move(name);
  record.header.capturedAtMs = 1'700'000'000'000 + identity;
  record.translations = {
    {
      ContProfStartKind::FuncEntry,
      0,
      2,
      executionCount,
    },
  };
  return record;
}

void expectCheckpointCounters(const std::string& path, size_t records) {
  EXPECT_EQ(records, ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.records"
  ).value_or(-1));
  EXPECT_EQ(std::filesystem::file_size(path), ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.bytes"
  ).value_or(-1));
}

void expectCheckpointRecords(
  const std::string& path,
  const std::vector<ContProfProfileRecord>& records
) {
  auto const checkpoint = readContProfCheckpointFile(path);
  ASSERT_TRUE(checkpoint);
  EXPECT_EQ(records, checkpoint->records);
}

void appendUint32(std::vector<uint8_t>& bytes, uint32_t value) {
  auto const data = reinterpret_cast<const uint8_t*>(&value);
  bytes.insert(bytes.end(), data, data + sizeof(value));
}

ProfileMetadata checkpointMetadata() {
  return {
    kContProfCheckpointMagic, 0, 0,
    repoSchemaId().str(), "checkpoint-test-host", "checkpoint-test", 12345
  };
}

std::vector<std::string> directoryEntries(const std::filesystem::path& path) {
  std::vector<std::string> names;
  for (auto const& entry : std::filesystem::directory_iterator{path}) {
    names.push_back(entry.path().filename().native());
  }
  std::sort(names.begin(), names.end());
  return names;
}

TEST(ContProfCheckpoint, RoundTripsRecordsAndCanonicalUnitPaths) {
  std::vector<ContProfProfileRecord> const expected{
    makeRecord("alpha", 1, 7),
    makeRecord("beta", 2, 11),
  };

  std::vector<std::string> const unitPaths{"src/alpha.php", "src/beta.php"};
  auto const metadata = checkpointMetadata();
  auto const encoded = serializeContProfCheckpoint(
    expected, {"src/beta.php", "src/alpha.php", "src/beta.php"},
    std::nullopt, metadata
  );
  ASSERT_TRUE(encoded);

  auto const decoded = deserializeContProfCheckpoint(
    folly::ByteRange{encoded->data(), encoded->size()}
  );
  ASSERT_TRUE(decoded);
  EXPECT_EQ(expected, decoded->records);
  EXPECT_EQ(unitPaths, decoded->unitPaths);
  EXPECT_EQ(encoded, serializeContProfCheckpoint(
    expected, unitPaths, std::nullopt, metadata
  ));
}

TEST(ContProfCheckpoint, ReadsHeaderWithoutDecodingBody) {
  std::vector<ContProfProfileRecord> const records{
    makeRecord("alpha", 1, 7), makeRecord("beta", 2, 11)
  };
  ExtensionRegistry::SerializedExtensions const extensions{
    {"apc", {'a', '\0', 'b'}}, {"servicerouter", {}}
  };
  auto metadata = checkpointMetadata();
  metadata.repoSignature = 0x123456789abcdef0;
  auto const encoded = serializeContProfCheckpoint(
    records, {"src/b.php", "src/a.php", "src/b.php"}, extensions, metadata
  );
  ASSERT_TRUE(encoded);
  auto body = folly::ByteRange{encoded->data(), encoded->size()};
  auto const header = deserializeContProfCheckpointHeader(body);
  ASSERT_TRUE(header);
  EXPECT_EQ(metadata.magic, header->metadata.magic);
  EXPECT_EQ(static_cast<off_t>(encoded->size()), header->metadata.extraDataOffset);
  EXPECT_EQ(metadata.repoSignature, header->metadata.repoSignature);
  uint32_t magic;
  off_t extraDataOffset;
  uint64_t signature;
  std::memcpy(&magic, encoded->data(), sizeof(magic));
  std::memcpy(&extraDataOffset, encoded->data() + sizeof(uint32_t),
              sizeof(extraDataOffset));
  std::memcpy(&signature, encoded->data() + sizeof(uint32_t) + sizeof(off_t),
              sizeof(signature));
  EXPECT_EQ(0x46525043, magic);
  EXPECT_EQ(static_cast<off_t>(encoded->size()), extraDataOffset);
  EXPECT_EQ(metadata.repoSignature, signature);
  EXPECT_EQ(metadata.repoSchema, header->metadata.repoSchema);
  EXPECT_EQ(metadata.producerHost, header->metadata.producerHost);
  EXPECT_EQ(metadata.tag, header->metadata.tag);
  EXPECT_EQ(metadata.createdAt, header->metadata.createdAt);
  EXPECT_EQ(2, header->recordCount);
  EXPECT_EQ(2, header->unitCount);
  EXPECT_EQ(extensions.size(), header->extensionCount);
  auto expectedExtensionBytes = sizeof(uint32_t);
  for (auto const& [name, payload] : extensions) {
    expectedExtensionBytes += 2 * sizeof(uint32_t) + name.size() + payload.size();
  }
  ASSERT_EQ(expectedExtensionBytes, header->extensionBytes);
  ASSERT_EQ(encoded->size(), header->extensionOffset + header->extensionBytes);
  uint32_t extensionCount;
  std::memcpy(&extensionCount, encoded->data() + header->extensionOffset,
              sizeof(extensionCount));
  EXPECT_EQ(extensions.size(), extensionCount);

  auto const headerBytes = encoded->size() - body.size();
  auto prefix = folly::ByteRange{encoded->data(), headerBytes};
  auto const prefixHeader = deserializeContProfCheckpointHeader(prefix);
  ASSERT_TRUE(prefixHeader);
  EXPECT_TRUE(prefix.empty());
  EXPECT_EQ(header->metadata.extraDataOffset,
            prefixHeader->metadata.extraDataOffset);
  EXPECT_EQ(metadata.repoSignature, prefixHeader->metadata.repoSignature);
  EXPECT_EQ(metadata.repoSchema, prefixHeader->metadata.repoSchema);
  EXPECT_EQ(header->extensionOffset, prefixHeader->extensionOffset);
  EXPECT_EQ(header->extensionBytes, prefixHeader->extensionBytes);
  for (size_t size = 0; size < headerBytes; ++size) {
    auto truncated = folly::ByteRange{encoded->data(), size};
    EXPECT_FALSE(deserializeContProfCheckpointHeader(truncated)) << size;
    EXPECT_EQ(size, truncated.size());
  }
  auto const decoded = deserializeContProfCheckpoint(
    folly::ByteRange{encoded->data(), encoded->size()}
  );
  ASSERT_TRUE(decoded);
  EXPECT_EQ(records, decoded->records);
}

TEST(ContProfCheckpoint, ExposesForeignSchemaButRejectsReplay) {
  std::vector<ContProfProfileRecord> const records{makeRecord("alpha", 1, 7)};
  auto metadata = checkpointMetadata();
  metadata.repoSchema += "-foreign";
  auto const encoded = serializeContProfCheckpoint(
    records, {}, std::nullopt, metadata
  );
  ASSERT_TRUE(encoded);
  auto body = folly::ByteRange{encoded->data(), encoded->size()};
  auto const header = deserializeContProfCheckpointHeader(body);
  ASSERT_TRUE(header);
  EXPECT_EQ(metadata.repoSchema, header->metadata.repoSchema);
  EXPECT_FALSE(deserializeContProfCheckpoint(
    folly::ByteRange{encoded->data(), encoded->size()}
  ));
  EXPECT_FALSE(deserializeContProfCheckpoint(body));
}

TEST(ContProfCheckpoint, RejectsUnknownRecordLayoutWithMatchingSchema) {
  auto encoded = serializeContProfCheckpoint({makeRecord("alpha", 1, 7)});
  ASSERT_TRUE(encoded);
  auto body = folly::ByteRange{encoded->data(), encoded->size()};
  auto const header = deserializeContProfCheckpointHeader(body);
  ASSERT_TRUE(header);
  ASSERT_EQ(repoSchemaId().str(), header->metadata.repoSchema);
  auto const recordOffset = encoded->size() - body.size() + 2 * sizeof(uint32_t);
  ASSERT_LE(recordOffset + sizeof(uint32_t), encoded->size());
  uint32_t const unknownVersion = 0;
  std::memcpy(encoded->data() + recordOffset,
              &unknownVersion, sizeof(unknownVersion));
  body = folly::ByteRange{encoded->data(), encoded->size()};
  // Header metadata still describes this build, but the body cannot be replayed.
  ASSERT_TRUE(deserializeContProfCheckpointHeader(body));
  EXPECT_FALSE(deserializeContProfCheckpoint(
    folly::ByteRange{encoded->data(), encoded->size()}
  ));
}

TEST(ContProfCheckpoint, CountsFileSchemaMismatches) {
  folly::test::TemporaryDirectory temp{"cont-prof-checkpoint"};
  auto const path = (temp.path() / "jit.cprof").native();
  auto const counter = [](const char* name) {
    return ServiceData::exportCounterByKey(name).value_or(0);
  };
  auto invalid = counter("jit.cprof.reader.files_invalid");
  auto mismatches = counter("jit.cprof.reader.files_schema_mismatch");
  std::vector<ContProfProfileRecord> const records{makeRecord("alpha", 1, 7)};

  auto metadata = checkpointMetadata();
  metadata.repoSchema += "-foreign";
  auto encoded = serializeContProfCheckpoint(records, {}, std::nullopt, metadata);
  ASSERT_TRUE(encoded);
  EXPECT_FALSE(deserializeContProfCheckpoint(
    folly::ByteRange{encoded->data(), encoded->size()}
  ));
  EXPECT_EQ(invalid, counter("jit.cprof.reader.files_invalid"));
  EXPECT_EQ(mismatches, counter("jit.cprof.reader.files_schema_mismatch"));

  ASSERT_TRUE(folly::writeFile(
    folly::StringPiece{reinterpret_cast<const char*>(encoded->data()),
                       encoded->size()},
    path.c_str()
  ));
  EXPECT_FALSE(readContProfCheckpointFile(path));
  EXPECT_EQ(++invalid, counter("jit.cprof.reader.files_invalid"));
  EXPECT_EQ(++mismatches, counter("jit.cprof.reader.files_schema_mismatch"));

  encoded = serializeContProfCheckpoint(records);
  ASSERT_TRUE(encoded);
  auto body = folly::ByteRange{encoded->data(), encoded->size()};
  ASSERT_TRUE(deserializeContProfCheckpointHeader(body));
  auto const headerBytes = encoded->size() - body.size();
  // An invalid header and an intact header with a missing body.
  for (auto const size : {size_t{0}, headerBytes}) {
    ASSERT_TRUE(folly::writeFile(
      folly::StringPiece{reinterpret_cast<const char*>(encoded->data()), size},
      path.c_str()
    ));
    EXPECT_FALSE(readContProfCheckpointFile(path));
    EXPECT_EQ(++invalid, counter("jit.cprof.reader.files_invalid"));
    EXPECT_EQ(mismatches, counter("jit.cprof.reader.files_schema_mismatch"));
  }

  ASSERT_TRUE(writeContProfCheckpointFile(path, records));
  expectCheckpointRecords(path, records);
  EXPECT_EQ(invalid, counter("jit.cprof.reader.files_invalid"));
  EXPECT_EQ(mismatches, counter("jit.cprof.reader.files_schema_mismatch"));
}

TEST(ContProfCheckpoint, RejectsHeaderlessBody) {
  auto const record = makeRecord("alpha", 1, 7);
  auto const encodedRecord = serializeContProfProfileRecord(record);
  ASSERT_TRUE(encodedRecord);
  std::string const path{"src/dependency.php"};
  ExtensionRegistry::SerializedExtensions const extensions{{"apc", {'x', '\0'}}};
  std::vector<uint8_t> legacy;
  appendUint32(legacy, 1);
  appendUint32(legacy, static_cast<uint32_t>(encodedRecord->size()));
  legacy.insert(legacy.end(), encodedRecord->begin(), encodedRecord->end());
  appendUint32(legacy, 1);
  appendUint32(legacy, static_cast<uint32_t>(path.size()));
  legacy.insert(legacy.end(), path.begin(), path.end());
  appendUint32(legacy, 1);
  for (auto const& [name, payload] : extensions) {
    appendUint32(legacy, static_cast<uint32_t>(name.size()));
    legacy.insert(legacy.end(), name.begin(), name.end());
    appendUint32(legacy, static_cast<uint32_t>(payload.size()));
    legacy.insert(legacy.end(), payload.begin(), payload.end());
  }
  EXPECT_FALSE(deserializeContProfCheckpoint(
    folly::ByteRange{legacy.data(), legacy.size()}
  ));

  auto const encoded = serializeContProfCheckpoint(
    {record}, {path}, extensions, checkpointMetadata()
  );
  ASSERT_TRUE(encoded);
  auto body = folly::ByteRange{encoded->data(), encoded->size()};
  ASSERT_TRUE(deserializeContProfCheckpointHeader(body));
  EXPECT_EQ(legacy, std::vector<uint8_t>(body.begin(), body.end()));
}

TEST(ContProfCheckpoint, RoundTripsOptionalExtensionData) {
  std::vector<ContProfProfileRecord> const records{makeRecord("alpha", 1, 7)};
  auto const metadata = checkpointMetadata();
  auto const withoutExtensions = serializeContProfCheckpoint(
    records, {}, std::nullopt, metadata
  );
  ASSERT_TRUE(withoutExtensions);
  auto baseBody = folly::ByteRange{
    withoutExtensions->data(), withoutExtensions->size()
  };
  auto const baseHeader = deserializeContProfCheckpointHeader(baseBody);
  ASSERT_TRUE(baseHeader);
  EXPECT_EQ(0, baseHeader->extensionCount);
  EXPECT_EQ(0, baseHeader->extensionOffset);
  EXPECT_EQ(0, baseHeader->extensionBytes);
  auto const oldCheckpoint = deserializeContProfCheckpoint(
    folly::ByteRange{withoutExtensions->data(), withoutExtensions->size()}
  );
  ASSERT_TRUE(oldCheckpoint);
  EXPECT_FALSE(oldCheckpoint->extensionData);

  for (auto const& snapshot :
       std::vector<ExtensionRegistry::SerializedExtensions>{
    {},
    {
      {"z_dependency", {'a', '\0', static_cast<char>(0xff)}},
      {"apc", {'x'}},
      {"apc", {'y'}},
      {"a_consumer", {}},
    },
  }) {
    auto const encoded = serializeContProfCheckpoint(
      records, {}, snapshot, metadata
    );
    ASSERT_TRUE(encoded);
    auto expectedExtensionBytes = sizeof(uint32_t);
    for (auto const& [name, payload] : snapshot) {
      expectedExtensionBytes += 2 * sizeof(uint32_t) + name.size() + payload.size();
    }
    ASSERT_EQ(withoutExtensions->size() + expectedExtensionBytes, encoded->size());
    auto body = folly::ByteRange{encoded->data(), encoded->size()};
    auto const header = deserializeContProfCheckpointHeader(body);
    ASSERT_TRUE(header);
    EXPECT_EQ(snapshot.size(), header->extensionCount);
    EXPECT_EQ(withoutExtensions->size(), header->extensionOffset);
    EXPECT_EQ(expectedExtensionBytes, header->extensionBytes);
    ASSERT_LE(baseBody.size(), body.size());
    EXPECT_TRUE(std::equal(baseBody.begin(), baseBody.end(), body.begin()));
    auto const decoded = deserializeContProfCheckpoint(
      folly::ByteRange{encoded->data(), encoded->size()}
    );
    ASSERT_TRUE(decoded);
    EXPECT_EQ(records, decoded->records);
    ASSERT_TRUE(decoded->extensionData);
    EXPECT_EQ(snapshot, *decoded->extensionData);
  }
}

TEST(ContProfCheckpoint, WriteBudgetIncludesManifestAndCompleteRecords) {
  std::vector<ContProfProfileRecord> const first{makeRecord("alpha", 1, 7)};
  std::vector<std::string> const paths{"src/alpha.php"};
  auto const metadata = checkpointMetadata();
  auto const one = serializeContProfCheckpoint(
    first, paths, std::nullopt, metadata
  );
  ASSERT_TRUE(one);
  auto& budget = Cfg::Jit::ContProfCheckpointMaxBytes;
  auto const saved = std::exchange(budget, one->size());
  SCOPE_EXIT { budget = saved; };

  auto both = first;
  both.push_back(makeRecord("beta", 2, 1));
  EXPECT_EQ(one, serializeContProfCheckpoint(both, paths, std::nullopt, metadata));
  --budget;
  EXPECT_FALSE(serializeContProfCheckpoint(first, paths, std::nullopt, metadata));
  budget = sizeof(uint32_t); // Room for an empty manifest, but not the header.
  EXPECT_FALSE(serializeContProfCheckpoint(first));
  budget = 0;
  EXPECT_FALSE(serializeContProfCheckpoint(first));
}

TEST(ContProfCheckpoint, ReservesWarmupBeforeTheFirstRecord) {
  folly::test::TemporaryDirectory temp{"cont-prof-checkpoint"};
  auto const path = temp.path().native() + "/checkpoint.cprof";
  auto const small = makeRecord("beta", 2, 11);
  auto const large = makeRecord("alpha", 1, 100);
  std::vector<std::string> const paths{"src/alpha.php", "src/beta.php"};
  ExtensionRegistry::SerializedExtensions const data{
    {"apc", {'a'}}, {"servicerouter", {'s'}}
  };
  ASSERT_TRUE(writeContProfCheckpointFile(path, {small}, paths, data));
  auto const size = std::filesystem::file_size(path);
  auto& budget = Cfg::Jit::ContProfCheckpointMaxBytes;
  auto const saved = std::exchange(budget, size);
  SCOPE_EXIT { budget = saved; };

  // The first record would fit only by dropping the extension batch.
  ASSERT_TRUE(writeContProfCheckpointFile(path, {large, small}, paths, data));
  EXPECT_EQ(size, std::filesystem::file_size(path));
  auto const link = path + ".previous";
  std::filesystem::create_hard_link(path, link);
  auto const extensionSkips = [] {
    return ServiceData::exportCounterByKey(
      "jit.cprof.checkpoint.extension_skips"
    ).value_or(0);
  };
  auto const before = extensionSkips();
  --budget; // The smallest record is one byte too large.
  EXPECT_FALSE(writeContProfCheckpointFile(path, {large, small}, paths, data));
  EXPECT_EQ(before + 1, extensionSkips());
  auto const encoded = serializeContProfProfileRecord(small);
  ASSERT_TRUE(encoded);
  budget -= sizeof(uint32_t) + encoded->size(); // One byte short of the count.
  EXPECT_FALSE(writeContProfCheckpointFile(path, {small}, paths, data));
  EXPECT_EQ(before + 2, extensionSkips());
  EXPECT_TRUE(std::filesystem::equivalent(link, path));
  expectCheckpointCounters(path, 1);
  auto const full = readContProfCheckpointFile(path);
  ASSERT_TRUE(full);
  EXPECT_EQ(std::vector{small}, full->records);
  EXPECT_EQ(paths, full->unitPaths);
  EXPECT_EQ(data, full->extensionData);
}

TEST(ContProfCheckpoint, ReservesExtensionBatchBeforePackingMoreRecords) {
  folly::test::TemporaryDirectory temp{"cont-prof-checkpoint"};
  auto const path = temp.path().native() + "/checkpoint.cprof";
  std::vector<ContProfProfileRecord> const records{
    makeRecord("alpha", 1, 7), makeRecord("beta", 2, 11)
  };
  std::vector<std::string> const paths{"src/alpha.php", "src/beta.php"};
  ExtensionRegistry::SerializedExtensions const data{
    {"apc", {'x'}}, {"servicerouter", {'y'}}
  };
  auto const gauge = [](const char* name) {
    return ServiceData::exportCounterByKey(name).value_or(-1);
  };
  ASSERT_TRUE(writeContProfCheckpointFile(path, records, paths, data));
  EXPECT_EQ(0, gauge("jit.cprof.checkpoint.dropped_record_bytes"));
  auto const size = std::filesystem::file_size(path);
  auto& budget = Cfg::Jit::ContProfCheckpointMaxBytes;
  auto const saved = std::exchange(budget, size - 1);
  SCOPE_EXIT { budget = saved; };

  auto const byteSkips = ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.byte_limit_skips"
  ).value_or(0);
  auto const extensionSkips = ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.extension_skips"
  ).value_or(0);
  ASSERT_TRUE(writeContProfCheckpointFile(path, records, paths, data));
  EXPECT_LE(std::filesystem::file_size(path), budget);
  auto const checkpoint = readContProfCheckpointFile(path);
  ASSERT_TRUE(checkpoint);
  ASSERT_EQ(1, checkpoint->records.size());
  EXPECT_EQ(records.back(), checkpoint->records.front());
  EXPECT_EQ(paths, checkpoint->unitPaths);
  EXPECT_EQ(data, checkpoint->extensionData);

  // A failed write must not replace the gauges for the file on disk.
  EXPECT_FALSE(writeContProfCheckpointFile(
    path + "/missing", {records.back()}, paths, data
  ));
  auto const kept = serializeContProfProfileRecord(records.back());
  auto const dropped = serializeContProfProfileRecord(records.front());
  ASSERT_TRUE(kept);
  ASSERT_TRUE(dropped);
  auto const recordBytes = 2 * sizeof(uint32_t) + kept->size();
  auto const droppedBytes = sizeof(uint32_t) + dropped->size();
  EXPECT_EQ(records.size(), gauge("jit.cprof.checkpoint.candidate_records"));
  EXPECT_EQ(recordBytes, gauge("jit.cprof.checkpoint.record_bytes"));
  EXPECT_EQ(droppedBytes, gauge("jit.cprof.checkpoint.dropped_record_bytes"));
  EXPECT_EQ(recordBytes + droppedBytes,
            gauge("jit.cprof.checkpoint.candidate_record_bytes"));
  EXPECT_EQ(3 * sizeof(uint32_t) + paths[0].size() + paths[1].size(),
            gauge("jit.cprof.checkpoint.manifest_bytes"));
  EXPECT_EQ(checkpoint->header.extensionBytes,
            gauge("jit.cprof.checkpoint.extension_bytes"));
  EXPECT_EQ(byteSkips + 1, ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.byte_limit_skips"
  ).value_or(-1));
  EXPECT_EQ(extensionSkips, ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.extension_skips"
  ).value_or(0));
}

TEST(ContProfCheckpoint, BoundsExtensionCount) {
  std::vector<ContProfProfileRecord> const records{makeRecord("alpha", 1, 7)};
  ExtensionRegistry::SerializedExtensions batch(1024, {"a", {}});
  auto encoded = serializeContProfCheckpoint(records, {}, batch);
  ASSERT_TRUE(encoded);
  auto body = folly::ByteRange{encoded->data(), encoded->size()};
  auto const header = deserializeContProfCheckpointHeader(body);
  ASSERT_TRUE(header);
  auto const decoded = deserializeContProfCheckpoint(
    folly::ByteRange{encoded->data(), encoded->size()}
  );
  ASSERT_TRUE(decoded);
  EXPECT_EQ(batch, decoded->extensionData);

  batch.push_back({"b", {}});
  EXPECT_FALSE(serializeContProfCheckpoint(records, {}, batch));

  // The header and batch must agree, even if the batch itself is valid.
  auto const countOffset = encoded->size() - body.size() - 3 * sizeof(uint32_t);
  auto const count = header->extensionCount - 1;
  std::memcpy(encoded->data() + countOffset, &count, sizeof(count));
  auto const mismatch = deserializeContProfCheckpoint(
    folly::ByteRange{encoded->data(), encoded->size()}
  );
  ASSERT_TRUE(mismatch);
  EXPECT_EQ(records, mismatch->records);
  EXPECT_FALSE(mismatch->extensionData);
}

TEST(ContProfCheckpoint, LargeExtensionBatchSharesTheCheckpointBudget) {
  std::vector<ContProfProfileRecord> const records{makeRecord("alpha", 1, 7)};
  auto const metadata = checkpointMetadata();
  auto const base = serializeContProfCheckpoint(records, {}, std::nullopt, metadata);
  ASSERT_TRUE(base);
  ExtensionRegistry::SerializedExtensions batch{{"a", {}}, {"b", {'x'}}};
  batch.front().payload.resize(32U << 20, 'x');
  auto const framing = sizeof(uint32_t) + 2 * (2 * sizeof(uint32_t) + 1);
  auto const bytes = framing + batch.front().payload.size() + 1;
  auto& budget = Cfg::Jit::ContProfCheckpointMaxBytes;
  auto const saved = std::exchange(budget, base->size() + bytes);
  SCOPE_EXIT { budget = saved; };

  auto const encoded = serializeContProfCheckpoint(records, {}, batch, metadata);
  ASSERT_TRUE(encoded);
  EXPECT_EQ(budget, encoded->size());
  --budget;
  EXPECT_FALSE(serializeContProfCheckpoint(records, {}, batch, metadata));
  auto const decoded = deserializeContProfCheckpoint(
    folly::ByteRange{encoded->data(), encoded->size()}
  );
  ASSERT_TRUE(decoded);
  EXPECT_EQ(batch, decoded->extensionData);
  EXPECT_EQ(bytes, decoded->header.extensionBytes);
}

TEST(ContProfCheckpoint, MalformedExtensionDataPreservesRecords) {
  std::vector<ContProfProfileRecord> const records{makeRecord("alpha", 1, 7)};
  std::vector<char> const payload{'x', '\0', 'y'};
  ExtensionRegistry::SerializedExtensions const snapshot{
    {"apc", payload}, {"servicerouter", payload}
  };
  auto const withoutExtensions = serializeContProfCheckpoint(records);
  auto const encoded = serializeContProfCheckpoint(records, {}, snapshot);
  ASSERT_TRUE(withoutExtensions);
  ASSERT_TRUE(encoded);

  for (size_t size = withoutExtensions->size() + 1;
       size < encoded->size(); ++size) {
    auto const decoded = deserializeContProfCheckpoint(
      folly::ByteRange{encoded->data(), size}
    );
    ASSERT_TRUE(decoded) << size;
    EXPECT_EQ(records, decoded->records);
    EXPECT_FALSE(decoded->extensionData);
  }

  for (auto bytes : {*withoutExtensions, *encoded}) {
    bytes.push_back(0);
    auto const decoded = deserializeContProfCheckpoint(
      folly::ByteRange{bytes.data(), bytes.size()}
    );
    ASSERT_TRUE(decoded);
    EXPECT_EQ(records, decoded->records);
    EXPECT_FALSE(decoded->extensionData);
  }

  auto corrupted = *encoded;
  auto const payloadSizeOffset =
    corrupted.size() - payload.size() - sizeof(uint32_t);
  std::fill_n(
    corrupted.begin() + payloadSizeOffset, sizeof(uint32_t), uint8_t{0xff}
  );
  auto const decoded = deserializeContProfCheckpoint(
    folly::ByteRange{corrupted.data(), corrupted.size()}
  );
  ASSERT_TRUE(decoded);
  EXPECT_EQ(records, decoded->records);
  EXPECT_FALSE(decoded->extensionData);

  for (auto const& name : std::vector<std::string>{
    "", std::string{"apc\0suffix", 10},
  }) {
    EXPECT_FALSE(serializeContProfCheckpoint(
      records, {}, ExtensionRegistry::SerializedExtensions{{name, payload}}
    ));

    auto invalidName = *encoded;
    auto const offset = withoutExtensions->size() + sizeof(uint32_t);
    if (name.empty()) {
      std::fill_n(invalidName.begin() + offset, sizeof(uint32_t), uint8_t{0});
    } else {
      invalidName[offset + sizeof(uint32_t)] = '\0';
    }
    auto const invalid = deserializeContProfCheckpoint(
      folly::ByteRange{invalidName.data(), invalidName.size()}
    );
    ASSERT_TRUE(invalid);
    EXPECT_EQ(records, invalid->records);
    EXPECT_FALSE(invalid->extensionData);
  }
}

TEST(ContProfCheckpoint, SkipsInvalidRecords) {
  folly::test::TemporaryDirectory temp{"cont-prof-checkpoint"};
  auto const path = temp.path().native() + "/checkpoint.cprof";
  auto const first = makeRecord("alpha", 1, 7);
  auto invalid = makeRecord("beta", 2, 11);
  invalid.header.capturedAtMs = 0;
  auto const last = makeRecord("gamma", 3, 13);

  ASSERT_TRUE(writeContProfCheckpointFile(path, {
    first,
    invalid,
    last,
  }));
  expectCheckpointCounters(path, 2);

  auto const decoded = readContProfCheckpointFile(path);
  ASSERT_TRUE(decoded);

  std::vector<ContProfProfileRecord> const expected{first, last};
  EXPECT_EQ(expected, decoded->records);
  EXPECT_TRUE(decoded->unitPaths.empty());
  EXPECT_EQ(expected.size(), decoded->header.recordCount);
}

TEST(ContProfCheckpoint, RejectsMalformedOrNoncanonicalInput) {
  auto const first = makeRecord("alpha", 1, 7);
  auto const second = makeRecord("beta", 2, 11);

  EXPECT_FALSE(serializeContProfCheckpoint({}));
  EXPECT_FALSE(serializeContProfCheckpoint({second, first}));
  EXPECT_FALSE(serializeContProfCheckpoint({first, first}));

  auto const encoded = serializeContProfCheckpoint(
    {first, second}, {"src/dependency.php"}
  );
  ASSERT_TRUE(encoded);

  for (size_t size = 0; size < encoded->size(); ++size) {
    EXPECT_FALSE(deserializeContProfCheckpoint(
      folly::ByteRange{encoded->data(), size}
    ));
  }

  auto body = folly::ByteRange{encoded->data(), encoded->size()};
  auto const header = deserializeContProfCheckpointHeader(body);
  ASSERT_TRUE(header);
  auto const countsOffset = encoded->size() - body.size() - 5 * sizeof(uint32_t);
  for (size_t field = 0; field < 2; ++field) {
    auto wrongCount = *encoded;
    auto const count = field == 0 ? header->recordCount + 1 : header->unitCount + 1;
    std::memcpy(wrongCount.data() + countsOffset + field * sizeof(uint32_t),
                &count, sizeof(count));
    EXPECT_FALSE(deserializeContProfCheckpoint(
      folly::ByteRange{wrongCount.data(), wrongCount.size()}
    ));
  }
}

TEST(ContProfCheckpoint, RequiresCanonicalUnitManifestFrame) {
  std::vector<ContProfProfileRecord> const records{makeRecord("alpha", 1, 7)};
  auto const encoded = serializeContProfCheckpoint(records);
  ASSERT_TRUE(encoded);
  auto body = folly::ByteRange{encoded->data(), encoded->size()};
  ASSERT_TRUE(deserializeContProfCheckpointHeader(body));
  auto const unitCountOffset = encoded->size() - body.size() -
    4 * sizeof(uint32_t);
  auto withoutManifest = *encoded;
  ASSERT_GE(body.size(), sizeof(uint32_t));
  withoutManifest.resize(withoutManifest.size() - sizeof(uint32_t));
  EXPECT_FALSE(deserializeContProfCheckpoint(
    folly::ByteRange{withoutManifest.data(), withoutManifest.size()}
  ));

  auto const withManifest = [&](const std::vector<std::string>& paths) {
    auto bytes = withoutManifest;
    auto const count = static_cast<uint32_t>(paths.size());
    std::memcpy(bytes.data() + unitCountOffset, &count, sizeof(count));
    appendUint32(bytes, count);
    for (auto const& path : paths) {
      appendUint32(bytes, static_cast<uint32_t>(path.size()));
      bytes.insert(bytes.end(), path.begin(), path.end());
    }
    return bytes;
  };
  std::vector<std::string> const validPaths{"src/a.php", "src/b.php"};
  auto const validBytes = withManifest(validPaths);
  auto const valid = deserializeContProfCheckpoint(
    folly::ByteRange{validBytes.data(), validBytes.size()}
  );
  ASSERT_TRUE(valid);
  EXPECT_EQ(records, valid->records);
  EXPECT_EQ(validPaths, valid->unitPaths);
  for (auto const& paths : std::vector<std::vector<std::string>>{
    {""}, {"/absolute.php"}, {"../outside.php"},
    {std::string{"src/a\0.php", 10}},
    {"src/b.php", "src/a.php"}, {"src/a.php", "src/a.php"},
  }) {
    auto const bytes = withManifest(paths);
    EXPECT_FALSE(deserializeContProfCheckpoint(
      folly::ByteRange{bytes.data(), bytes.size()}
    ));
  }
  for (auto const& path : {"", "/absolute.php", "../outside.php"}) {
    EXPECT_FALSE(serializeContProfCheckpoint(records, {path}));
  }

  auto oversizedCount = withoutManifest;
  auto const count = uint32_t{0xffffffff};
  std::memcpy(oversizedCount.data() + unitCountOffset, &count, sizeof(count));
  appendUint32(oversizedCount, count);
  EXPECT_FALSE(deserializeContProfCheckpoint(
    folly::ByteRange{oversizedCount.data(), oversizedCount.size()}
  ));
}

TEST(ContProfCheckpoint, AtomicallyReplacesFile) {
  folly::test::TemporaryDirectory temp{"cont-prof-checkpoint"};
  auto const path = temp.path().native() + "/checkpoint.cprof";
  auto const failures = ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.write_failures"
  ).value_or(0);

  std::vector<ContProfProfileRecord> const first{
    makeRecord("alpha", 1, 7),
  };
  ASSERT_TRUE(writeContProfCheckpointFile(path, first));
  expectCheckpointRecords(path, first);
  expectCheckpointCounters(path, first.size());

  EXPECT_FALSE(writeContProfCheckpointFile(path, {}));
  expectCheckpointRecords(path, first);
  expectCheckpointCounters(path, first.size());
  EXPECT_EQ(failures + 1, ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.write_failures"
  ).value_or(-1));

  std::vector<ContProfProfileRecord> const replacement{
    makeRecord("alpha", 1, 7),
    makeRecord("beta", 2, 11),
  };
  EXPECT_FALSE(writeContProfCheckpointFile(
    temp.path().native() + "/missing/checkpoint.cprof", replacement
  ));
  expectCheckpointCounters(path, first.size());
  EXPECT_EQ(failures + 2, ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.write_failures"
  ).value_or(-1));
  std::vector<std::string> const unitPaths{"src/dependency.php"};
  ASSERT_TRUE(writeContProfCheckpointFile(path, replacement, unitPaths));
  auto const decoded = readContProfCheckpointFile(path);
  ASSERT_TRUE(decoded);
  EXPECT_EQ(replacement, decoded->records);
  EXPECT_EQ(unitPaths, decoded->unitPaths);
  expectCheckpointCounters(path, replacement.size());
  EXPECT_EQ(failures + 2, ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.write_failures"
  ).value_or(-1));
}

void expectPackedRecords(
  const std::vector<ContProfProfileRecord>& records,
  const std::vector<ContProfProfileRecord>& expected
) {
  auto const metadata = checkpointMetadata();
  std::vector<std::string> const paths{"src/dependency.php"};
  ExtensionRegistry::SerializedExtensions const data{
    {"apc", {'a'}}, {"servicerouter", {'s'}}
  };
  auto const packed = serializeContProfCheckpoint(expected, paths, data, metadata);
  ASSERT_TRUE(packed);
  auto& budget = Cfg::Jit::ContProfCheckpointMaxBytes;
  auto const saved = std::exchange(budget, packed->size());
  SCOPE_EXIT { budget = saved; };
  EXPECT_EQ(packed, serializeContProfCheckpoint(records, paths, data, metadata));
}

TEST(ContProfCheckpoint, DiscountsLateOptimizationWithoutPickingEarliest) {
  auto late = makeRecord("a", 1, 100);
  auto early = makeRecord("b", 2, 10);
  auto middle = makeRecord("c", 3, 30);
  late.header.requestsBeforeOptimize = 99;
  middle.header.requestsBeforeOptimize = 3;
  // Equal frame sizes and region lengths: 100/10, 10/1, 30/2.
  expectPackedRecords({late, early, middle}, {middle});
  expectPackedRecords({late, early, middle}, {late, early, middle});
}

TEST(ContProfCheckpoint, CompactsPrefixAndAppendsInKeyOrder) {
  auto const cold = makeRecord("a", 1, 1);
  auto const first = makeRecord("b", 2, 20);
  auto const tied = makeRecord("c", 3, 20);
  auto loop = makeRecord("d", 4, 1);
  loop.translations.push_back({ContProfStartKind::Bytecode, 1, 3, 500});
  expectPackedRecords({cold, first, tied, loop}, {first, loop});
}

TEST(ContProfCheckpoint, PrefersMoreWorkPerFramedByte) {
  auto const first = makeRecord("b", 2, 10);
  auto const second = makeRecord("c", 3, 10);
  auto const frame = serializeContProfProfileRecord(first);
  ASSERT_TRUE(frame);
  auto const large = makeRecord(std::string(frame->size() / 3, 'a'), 1, 13);
  auto const encoded = serializeContProfProfileRecord(large);
  ASSERT_TRUE(encoded);
  ASSERT_LT(encoded->size(), 2 * frame->size());
  expectPackedRecords({large, first, second}, {first, second});
}

TEST(ContProfCheckpoint, LargeCountsDoNotWrap) {
  auto a = makeRecord("a", 1, 500);
  auto b = makeRecord("b", 2, uint64_t{1} << 63);
  b.header.requestsBeforeOptimize = UINT64_MAX;
  expectPackedRecords({a, b}, {b});
  a.header.requestsBeforeOptimize = UINT64_MAX;
  b = makeRecord("b", 2, 1);
  expectPackedRecords({a, b}, {b});
}

TEST(ContProfCheckpoint, BothLimitsUseTheSameRanking) {
  folly::test::TemporaryDirectory temp{"cont-prof-checkpoint"};
  auto const path = temp.path().native() + "/checkpoint.cprof";
  constexpr size_t recordLimit = 100'000;
  std::vector<ContProfProfileRecord> records;
  records.reserve(recordLimit + 1);
  for (size_t i = 0; i <= recordLimit; ++i) {
    records.push_back(makeRecord(std::to_string(1'000'000 + i), 1, 2));
    records.back().ordering.samples = 10;
  }
  // The last record wins on work despite losing on samples. All others tie.
  records.back().ordering.samples = 1;
  records.back().translations.front().executionCount = 100;
  auto const skips = ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.record_limit_skips"
  ).value_or(0);
  ASSERT_TRUE(writeContProfCheckpointFile(path, records));
  expectCheckpointCounters(path, recordLimit);
  EXPECT_EQ(skips + 1, ServiceData::exportCounterByKey(
    "jit.cprof.checkpoint.record_limit_skips"
  ).value_or(-1));
  expectPackedRecords(records, {records.back()});

  auto const decoded = readContProfCheckpointFile(path);
  ASSERT_TRUE(decoded);
  records.erase(records.end() - 2);
  EXPECT_EQ(records, decoded->records);
}

void writeRetainedCheckpointGeneration(
  const std::string& directory,
  size_t generation
) {
  ASSERT_EQ(0, numContProfProfileRecords());
  auto const original = makeRecord("rotation_original", 1, 7);
  if (generation == 0) {
    ASSERT_TRUE(retainContProfProfileRecord(original));
  } else {
    auto const input = readContProfCheckpointDirectory(directory);
    ASSERT_TRUE(input);
    ASSERT_EQ(generation, input->records.size());
    auto const stored = std::find(
      input->records.begin(), input->records.end(), original
    );
    ASSERT_NE(input->records.end(), stored);
    for (auto const& record : input->records) {
      ASSERT_TRUE(retainContProfProfileRecord(record));
    }
    // Distinct synthetic records stand in for newly captured functions. The
    // real-capture replacement path is exercised in ContProfCaptureTest.
    ASSERT_TRUE(retainContProfProfileRecord(makeRecord(
      "rotation_" + std::to_string(generation),
      static_cast<uint8_t>(generation + 1),
      11 + generation
    )));
  }

  auto const records = snapshotContProfProfileRecords();
  ASSERT_EQ(generation + 1, records.size());
  auto const path = directory + "/jit.cprof";
  ASSERT_TRUE(writeContProfCheckpointFile(path, records));
  expectCheckpointRecords(path, records);
}

TEST(ContProfCheckpoint, CarriesOriginalThroughTwentyFiveProcessGenerations) {
  // GTest's threadsafe death tests re-exec this test for each generation. Keep
  // the parent-owned directory across re-execs, but not the controller's map.
  constexpr auto environment = "HHVM_CPROF_ROTATION_TEST_DIRECTORY";
  auto const inherited = std::getenv(environment);
  std::unique_ptr<folly::test::TemporaryDirectory> temporary;
  std::string directory;
  if (inherited) {
    directory = inherited;
  } else {
    temporary = std::make_unique<folly::test::TemporaryDirectory>(
      "cont-prof-checkpoint-generations"
    );
    directory = temporary->path().native();
    ASSERT_EQ(0, ::setenv(environment, directory.c_str(), 1));
  }
  SCOPE_EXIT { if (!inherited) ::unsetenv(environment); };
  auto const oldDeathTestStyle = GTEST_FLAG_GET(death_test_style);
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  SCOPE_EXIT { GTEST_FLAG_SET(death_test_style, oldDeathTestStyle); };

  constexpr size_t generations = 25;
  for (size_t generation = 0; generation < generations; ++generation) {
    // No parent assertions inside the loop: a re-exec skips the earlier
    // ASSERT_EXIT statements before reaching its own generation.
    ASSERT_EXIT({
      std::thread{[&] {
        HphpSessionAndThread session{Treadmill::SessionKind::UnitTests};
        writeRetainedCheckpointGeneration(directory, generation);
      }}.join();
      auto const result = testing::UnitTest::GetInstance()
        ->current_test_info()->result();
      for (int i = 0; i < result->total_part_count(); ++i) {
        auto const& part = result->GetTestPartResult(i);
        if (!part.failed()) continue;
        std::fprintf(
          stderr, "%s:%d\n%s\n",
          part.file_name() ? part.file_name() : "unknown",
          part.line_number(), part.message()
        );
      }
      std::fflush(stderr);
      std::_Exit(testing::Test::HasFailure() ? 1 : 0);
    }, testing::ExitedWithCode(0), "");
  }

  EXPECT_EQ(std::vector<std::string>{"jit.cprof"}, directoryEntries(directory));
  auto const input = readContProfCheckpointDirectory(directory);
  ASSERT_TRUE(input);
  EXPECT_EQ(1, input->filesRead);
  ASSERT_EQ(generations, input->records.size());
  auto const original = makeRecord("rotation_original", 1, 7);
  EXPECT_NE(input->records.end(), std::find(
    input->records.begin(), input->records.end(), original
  ));
}

TEST(ContProfCheckpoint, ActivatesOnlyWhileWriterIsRunning) {
  folly::test::TemporaryDirectory temp{"cont-prof-checkpoint-activation"};

  auto const writerCounters = [] {
    std::vector<std::string> const keys{
      "jit.cprof.writer.active",
      "jit.cprof.writer.start_attempts",
      "jit.cprof.writer.start_failures",
      "jit.cprof.writer.checkpoint_attempts",
      "jit.cprof.writer.empty_checkpoint_skips",
      "jit.cprof.writer.not_server_mode",
      "jit.cprof.writer.capture_disabled",
      "jit.cprof.writer.zero_interval",
      "jit.cprof.writer.deserialized_prof_data",
      "jit.cprof.writer.invalid_directory",
      "jit.cprof.writer.thread_start_failure",
      "jit.cprof.writer.unexpected_stop",
    };
    ServiceData::CounterMap counters;
    for (auto const& key : keys) {
      counters.emplace(key, ServiceData::exportCounterByKey(key).value_or(0));
    }
    return counters;
  };
  auto expectedCounters = writerCounters();
  ASSERT_EQ(size_t{12}, expectedCounters.size());
  ASSERT_EQ(0, expectedCounters.at("jit.cprof.writer.active"));

  auto const oldServerMode = std::exchange(Cfg::Server::Mode, false);
  auto const oldCaptureEnabled =
    std::exchange(Cfg::Jit::ContProfCaptureEnabled, true);
  auto const oldInterval = std::exchange(
    Cfg::Jit::ContProfCheckpointIntervalSeconds,
    uint32_t{3600}
  );
  auto const oldDirectory = std::exchange(
    Cfg::Jit::ContProfCheckpointDirectory,
    temp.path().native()
  );
  SCOPE_EXIT {
    stopContProfCheckpointWriter();
    Cfg::Server::Mode = oldServerMode;
    Cfg::Jit::ContProfCaptureEnabled = oldCaptureEnabled;
    Cfg::Jit::ContProfCheckpointIntervalSeconds = oldInterval;
    Cfg::Jit::ContProfCheckpointDirectory = oldDirectory;
  };

  ++expectedCounters["jit.cprof.writer.start_attempts"];
  ++expectedCounters["jit.cprof.writer.not_server_mode"];
  startContProfCheckpointWriter();
  EXPECT_FALSE(contProfActive());
  EXPECT_FALSE(contProfActive());
  EXPECT_EQ(0, ServiceData::exportCounterByKey("jit.cprof.writer.active").value_or(-1));
  EXPECT_EQ(expectedCounters, writerCounters());

  Cfg::Server::Mode = true;
  Cfg::Jit::ContProfCaptureEnabled = false;
  ++expectedCounters["jit.cprof.writer.start_attempts"];
  ++expectedCounters["jit.cprof.writer.capture_disabled"];
  startContProfCheckpointWriter();
  EXPECT_FALSE(contProfActive());
  EXPECT_EQ(expectedCounters, writerCounters());

  Cfg::Jit::ContProfCaptureEnabled = true;
  Cfg::Jit::ContProfCheckpointIntervalSeconds = 0;
  ++expectedCounters["jit.cprof.writer.start_attempts"];
  ++expectedCounters["jit.cprof.writer.zero_interval"];
  startContProfCheckpointWriter();
  EXPECT_FALSE(contProfActive());
  EXPECT_EQ(expectedCounters, writerCounters());

  Cfg::Jit::ContProfCheckpointIntervalSeconds = 3600;
  Cfg::Jit::ContProfCheckpointDirectory.clear();
  ++expectedCounters["jit.cprof.writer.start_attempts"];
  ++expectedCounters["jit.cprof.writer.start_failures"];
  ++expectedCounters["jit.cprof.writer.invalid_directory"];
  startContProfCheckpointWriter();
  EXPECT_FALSE(contProfActive());
  EXPECT_EQ(expectedCounters, writerCounters());

  Cfg::Jit::ContProfCheckpointDirectory = temp.path().native() + "/missing";
  ++expectedCounters["jit.cprof.writer.start_attempts"];
  ++expectedCounters["jit.cprof.writer.start_failures"];
  ++expectedCounters["jit.cprof.writer.invalid_directory"];
  startContProfCheckpointWriter();
  EXPECT_FALSE(contProfActive());
  EXPECT_EQ(expectedCounters, writerCounters());

  Cfg::Jit::ContProfCheckpointDirectory = temp.path().native();
  ++expectedCounters["jit.cprof.writer.start_attempts"];
  expectedCounters["jit.cprof.writer.active"] = 1;
  startContProfCheckpointWriter();
  EXPECT_TRUE(contProfActive());
  EXPECT_EQ(expectedCounters, writerCounters());

  // Already-running starts and eligibility checks must not count new attempts.
  startContProfCheckpointWriter();
  EXPECT_TRUE(contProfActive());
  EXPECT_EQ(expectedCounters, writerCounters());

  // The writer gauge reports thread state, not dynamic capture eligibility.
  Cfg::Jit::ContProfCaptureEnabled = false;
  startContProfCheckpointWriter();
  EXPECT_FALSE(contProfActive());
  EXPECT_EQ(expectedCounters, writerCounters());
  Cfg::Jit::ContProfCaptureEnabled = true;

  // A standalone run exercises the empty flush; other capture tests may have
  // already retained records in this process. Stop joins the final flush.
  if (numContProfProfileRecords() == 0) {
    ++expectedCounters["jit.cprof.writer.empty_checkpoint_skips"];
  }
  ++expectedCounters["jit.cprof.writer.checkpoint_attempts"];
  expectedCounters["jit.cprof.writer.active"] = 0;
  stopContProfCheckpointWriter();
  EXPECT_FALSE(contProfActive());
  EXPECT_EQ(0, ServiceData::exportCounterByKey("jit.cprof.writer.active").value_or(-1));
  EXPECT_EQ(expectedCounters, writerCounters());

  stopContProfCheckpointWriter();
  EXPECT_EQ(expectedCounters, writerCounters());
}

TEST(ContProfCheckpoint, WriterDoesNotAdvanceRequestCounters) {
  folly::test::TemporaryDirectory temp{"cont-prof-checkpoint-requests"};
  auto const oldServerMode = std::exchange(Cfg::Server::Mode, true);
  auto const oldCapture = std::exchange(Cfg::Jit::ContProfCaptureEnabled, true);
  auto const oldInterval = std::exchange(
    Cfg::Jit::ContProfCheckpointIntervalSeconds, uint32_t{3600}
  );
  auto const oldDirectory = std::exchange(
    Cfg::Jit::ContProfCheckpointDirectory, temp.path().native()
  );
  SCOPE_EXIT {
    stopContProfCheckpointWriter();
    Cfg::Server::Mode = oldServerMode;
    Cfg::Jit::ContProfCaptureEnabled = oldCapture;
    Cfg::Jit::ContProfCheckpointIntervalSeconds = oldInterval;
    Cfg::Jit::ContProfCheckpointDirectory = oldDirectory;
  };

  auto const record = makeRecord("writer_request_accounting", 74, 7);
  ASSERT_TRUE(retainContProfProfileRecord(record));
  auto const requests = requestCount();
  auto const vmRequests = ServiceData::exportCounterByKey(
    "vm.requests.sum"
  ).value_or(0);

  startContProfCheckpointWriter();
  ASSERT_TRUE(contProfActive());
  stopContProfCheckpointWriter();

  auto const checkpoint = readContProfCheckpointFile(
    (temp.path() / kContProfCheckpointFilename).native()
  );
  ASSERT_TRUE(checkpoint);
  EXPECT_NE(checkpoint->records.end(), std::find(
    checkpoint->records.begin(), checkpoint->records.end(), record
  ));
  EXPECT_EQ(requests, requestCount());
  EXPECT_EQ(vmRequests, ServiceData::exportCounterByKey(
    "vm.requests.sum"
  ).value_or(0));
}

TEST(ContProfCheckpoint, WriterPreservesAPCKeysWhenWarmupDoesNotFit) {
  folly::test::TemporaryDirectory temp{"cont-prof-checkpoint-apc"};
  folly::test::TemporaryDirectory next{"cont-prof-checkpoint-restart"};
  auto const apc = ExtensionRegistry::get("apc");
  ASSERT_NE(nullptr, apc);
  auto const key = OptString{"cont-prof-checkpoint-apc:original"};
  auto const freshKey = OptString{"cont-prof-checkpoint-apc:fresh"};
  auto& budget = Cfg::Jit::ContProfCheckpointMaxBytes;
  auto const saved = std::exchange(budget, 1U << 20);
  auto const oversizedKey = OptString{
    std::string{"cont-prof-checkpoint-apc:"} + std::string(budget, 'x')
  };
  auto const oldServerMode = std::exchange(Cfg::Server::Mode, true);
  auto const oldCapture = std::exchange(Cfg::Jit::ContProfCaptureEnabled, true);
  auto const oldInterval = std::exchange(
    Cfg::Jit::ContProfCheckpointIntervalSeconds, uint32_t{1}
  );
  auto const oldDirectory = std::exchange(
    Cfg::Jit::ContProfCheckpointDirectory, temp.path().native()
  );
  auto const oldPrefixes = apcExtension::SerializePrefix;
  auto const oldWarmupData = apc->getWarmupData();
  apcExtension::SerializePrefix = {"cont-prof-checkpoint-apc:"};
  apc->setWarmupData(nullptr);
  SCOPE_EXIT {
    stopContProfCheckpointWriter();
    budget = saved;
    HHVM_FN(apc_delete)(Variant{key});
    HHVM_FN(apc_delete)(Variant{freshKey});
    HHVM_FN(apc_delete)(Variant{oversizedKey});
    apcExtension::SerializePrefix = oldPrefixes;
    if (auto const data = apc->getWarmupData()) DecRefSharedArray(data);
    apc->setWarmupData(oldWarmupData);
    Cfg::Server::Mode = oldServerMode;
    Cfg::Jit::ContProfCaptureEnabled = oldCapture;
    Cfg::Jit::ContProfCheckpointIntervalSeconds = oldInterval;
    Cfg::Jit::ContProfCheckpointDirectory = oldDirectory;
  };

  auto const waitUntil = [](auto&& ready) {
    auto const deadline = std::chrono::steady_clock::now() +
      std::chrono::seconds{15};
    do {
      if (ready()) return true;
      std::this_thread::sleep_for(std::chrono::milliseconds{10});
    } while (std::chrono::steady_clock::now() < deadline);
    return ready();
  };
  auto const counter = [](const char* name) {
    return ServiceData::exportCounterByKey(name).value_or(-1);
  };
  auto const waitForExtensionSkip = [&] {
    auto const failures = counter("jit.cprof.checkpoint.extension_skips");
    return waitUntil([&] {
      return counter("jit.cprof.checkpoint.extension_skips") > failures;
    });
  };
  auto const payloadFor = [](std::string_view name) {
    BlobEncoder encoder;
    encoder.lazyCount([&] {
      if (!name.empty()) encoder(name);
      return name.empty() ? uint32_t{0} : uint32_t{1};
    });
    return encoder.take();
  };
  auto const path = (temp.path() / kContProfCheckpointFilename).native();
  std::optional<ContProfCheckpoint> checkpoint;
  ExtensionRegistry::SerializedExtension const* apcSnapshot = nullptr;
  auto const readSnapshot = [&] {
    checkpoint = readContProfCheckpointFile(path);
    if (!checkpoint || !checkpoint->extensionData) return false;
    auto const& extensions = *checkpoint->extensionData;
    auto const found = std::find_if(
      extensions.begin(), extensions.end(),
      [](auto const& data) { return data.name == "apc"; }
    );
    if (found == extensions.end()) return false;
    apcSnapshot = &*found;
    return true;
  };

  auto const record = makeRecord("writer_apc_retention", 73, 7);
  ASSERT_TRUE(retainContProfProfileRecord(record));
  ASSERT_TRUE(HHVM_FN(apc_store)(Variant{key}, Variant{1}).toBoolean());
  startContProfCheckpointWriter();
  ASSERT_TRUE(contProfActive());
  ASSERT_TRUE(waitUntil(readSnapshot));
  EXPECT_EQ(payloadFor(key.data()), apcSnapshot->payload);

  ASSERT_TRUE(HHVM_FN(apc_store)(Variant{oversizedKey}, Variant{1}).toBoolean());
  ASSERT_TRUE(waitForExtensionSkip());
  ASSERT_TRUE(readSnapshot());
  EXPECT_EQ(payloadFor(key.data()), apcSnapshot->payload);
  prepareContProfStartupCandidates({}, 0, {}, {*apcSnapshot});
  auto const warmup = apc->getWarmupData();
  ASSERT_NE(nullptr, warmup);
  ASSERT_EQ(1, warmup->size());
  auto const restoredKey = warmup->get(int64_t{0});
  ASSERT_TRUE(isStringType(restoredKey.m_type));
  EXPECT_STREQ(key.data(), restoredKey.m_data.pstr->data());

  HHVM_FN(apc_delete)(Variant{oversizedKey});
  HHVM_FN(apc_delete)(Variant{key});
  auto const emptyPayload = payloadFor({});
  ASSERT_TRUE(waitUntil([&] {
    return readSnapshot() && apcSnapshot->payload == emptyPayload;
  }));

  ASSERT_TRUE(HHVM_FN(apc_store)(Variant{freshKey}, Variant{1}).toBoolean());
  auto const freshPayload = payloadFor(freshKey.data());
  ASSERT_TRUE(waitUntil([&] {
    return readSnapshot() && apcSnapshot->payload == freshPayload;
  }));

  ASSERT_TRUE(HHVM_FN(apc_store)(Variant{oversizedKey}, Variant{1}).toBoolean());
  ASSERT_TRUE(waitForExtensionSkip());
  ASSERT_TRUE(readSnapshot());
  EXPECT_EQ(freshPayload, apcSnapshot->payload);
  auto const writes = counter("jit.cprof.checkpoint.write_successes");
  stopContProfCheckpointWriter();
  EXPECT_EQ(writes, counter("jit.cprof.checkpoint.write_successes"));
  ASSERT_TRUE(readSnapshot());
  EXPECT_EQ(freshPayload, apcSnapshot->payload);
  EXPECT_NE(checkpoint->records.end(), std::find(
    checkpoint->records.begin(), checkpoint->records.end(), record
  ));

  // A failed first snapshot must not reuse a previous writer's batch.
  auto const failures = counter("jit.cprof.checkpoint.extension_skips");
  Cfg::Jit::ContProfCheckpointDirectory = next.path().native();
  Cfg::Jit::ContProfCheckpointIntervalSeconds = 3600;
  startContProfCheckpointWriter();
  ASSERT_TRUE(contProfActive());
  stopContProfCheckpointWriter();
  EXPECT_EQ(failures + 1, counter("jit.cprof.checkpoint.extension_skips"));
  EXPECT_TRUE(directoryEntries(next.path()).empty());
}

}
}
