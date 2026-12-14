/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "watchman/PDU.h"
#include <folly/Unit.h>
#include <folly/portability/GTest.h>
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <string>
#include <utility>
#include "watchman/fs/FileDescriptor.h"
#include "watchman/thirdparty/jansson/jansson.h"
#include "watchman/watchman_stream.h"

using namespace watchman;

namespace {
class MemoryStream : public Stream {
 public:
  explicit MemoryStream(
      std::string input = {},
      size_t chunk = std::numeric_limits<int>::max())
      : input_(std::move(input)), chunk_(chunk) {}

  int read(void* output, int size) override {
    ++reads;
    if (size <= 0) {
      errno = EINVAL;
      return -1;
    }
    const auto count = std::min(
        {input_.size() - position_, static_cast<size_t>(size), chunk_});
    std::memcpy(output, input_.data() + position_, count);
    position_ += count;
    errno = 0;
    return static_cast<int>(count);
  }
  int write(const void* data, int size) override {
    if (size < 0) {
      errno = EINVAL;
      return -1;
    }
    written.append(static_cast<const char*>(data), size);
    return size;
  }
  Event* getEvents() override {
    return nullptr;
  }
  void setNonBlock(bool value) override {
    nonBlocking = value;
    errno = 0;
  }
  bool rewind() override {
    position_ = 0;
    return true;
  }
  bool shutdown() override {
    return true;
  }
  bool peerIsOwner() override {
    return true;
  }
  pid_t getPeerProcessID() const override {
    return 0;
  }
  const FileDescriptor& getFileDescriptor() const override {
    return descriptor_;
  }

  size_t reads = 0;
  bool nonBlocking = true;
  std::string written;

 private:
  std::string input_;
  size_t chunk_;
  size_t position_ = 0;
  FileDescriptor descriptor_;
};

std::string bserHeader(uint32_t version, int64_t length) {
  std::string header{'\0', static_cast<char>(version)};
  if (version == 2) {
    const uint32_t capabilities = 0;
    header.append(
        reinterpret_cast<const char*>(&capabilities), sizeof(capabilities));
  }
  header.push_back('\x06'); // BSER int64, followed by native-endian bytes.
  header.append(reinterpret_cast<const char*>(&length), sizeof(length));
  return header;
}
} // namespace

TEST(PduBuffer, growsOrdinaryCapacity) {
  EXPECT_EQ(nextPduBufferCapacity(8192), 16384);
  EXPECT_EQ(nextPduBufferCapacity(16384), 32768);
}

TEST(PduBuffer, unrepresentableGrowthBoundary) {
  EXPECT_FALSE(nextPduBufferCapacity(0));
  EXPECT_FALSE(nextPduBufferCapacity(kMaxPduBufferSize));
  EXPECT_FALSE(nextPduBufferCapacity(uint32_t{1} << 31));
  EXPECT_FALSE(nextPduBufferCapacity(std::numeric_limits<uint32_t>::max()));
  EXPECT_EQ(nextPduBufferCapacity(uint32_t{1} << 30), kMaxPduBufferSize);
  EXPECT_EQ(nextPduBufferCapacity(kMaxPduBufferSize - 1), kMaxPduBufferSize);
}

TEST(PduBuffer, growthMakesBoundedProgress) {
  uint32_t capacity = 1;
  for (int step = 0; step < 32 && capacity < kMaxPduBufferSize; ++step) {
    const auto next = nextPduBufferCapacity(capacity);
    ASSERT_TRUE(next);
    ASSERT_GT(*next, capacity);
    ASSERT_LE(*next, kMaxPduBufferSize);
    capacity = *next;
  }
  EXPECT_EQ(capacity, kMaxPduBufferSize);
  EXPECT_FALSE(nextPduBufferCapacity(capacity));
}

TEST(PduBuffer, growsForOrdinaryJsonAndRoundTrips) {
  const std::string input = "{\"data\":\"" + std::string(512, 'a') + "\"}\n";
  MemoryStream stream(input, 3);
  PduBuffer buffer;
  ASSERT_GE(buffer.allocd, 16);
  // Limit bookkeeping within the real allocation to exercise small
  // reallocations.
  buffer.allocd = 16;
  json_error_t error{};
  const auto value = buffer.decodeNext(&stream, &error);
  ASSERT_TRUE(value) << error.text;
  EXPECT_GE(buffer.allocd, input.size());
  EXPECT_LE(buffer.allocd, kMaxPduBufferSize);
  EXPECT_EQ(buffer.rpos, buffer.wpos);
  PduBuffer encoder;
  MemoryStream output;
  const auto result = encoder.jsonEncodeToStream(*value, &output, JSON_COMPACT);
  ASSERT_FALSE(result.hasError());
  EXPECT_EQ(output.written, input);
}

TEST(PduBuffer, growsForFragmentedBserInBothVersions) {
  const std::string json = "{\"data\":\"" + std::string(512, 'b') + "\"}\n";
  json_error_t error{};
  const auto value = json_loadb(json.data(), json.size(), 0, &error);
  ASSERT_TRUE(value);
  for (uint32_t version : {1, 2}) {
    SCOPED_TRACE(version);
    PduBuffer encoder;
    MemoryStream encoded;
    ASSERT_FALSE(
        encoder.bserEncodeToStream(version, 0, *value, &encoded).hasError());
    MemoryStream input(encoded.written, 3);
    PduBuffer decoder;
    ASSERT_GE(decoder.allocd, 16);
    decoder.allocd = 16;
    const auto result = decoder.decodeNext(&input, &error);
    ASSERT_TRUE(result) << error.text;
    EXPECT_GT(decoder.allocd, 16);
    EXPECT_LE(decoder.allocd, kMaxPduBufferSize);
    EXPECT_EQ(decoder.rpos, decoder.wpos);
    EXPECT_TRUE(input.nonBlocking);
    PduBuffer output;
    MemoryStream roundtrip;
    ASSERT_FALSE(output.jsonEncodeToStream(*result, &roundtrip, JSON_COMPACT)
                     .hasError());
    EXPECT_EQ(roundtrip.written, json);
  }
}

TEST(PduBuffer, rejectsInvalidBserSizesBeforeAllocation) {
  for (uint32_t version : {1, 2}) {
    for (int64_t length :
         {-int64_t{1},
          int64_t{std::numeric_limits<int>::max()},
          int64_t{1} << 32,
          std::numeric_limits<int64_t>::max()}) {
      SCOPED_TRACE(version);
      SCOPED_TRACE(length);
      MemoryStream stream(bserHeader(version, length));
      PduBuffer buffer;
      const auto pointer = buffer.buf;
      const auto capacity = buffer.allocd;
      json_error_t error{};
      errno = EAGAIN;
      EXPECT_FALSE(buffer.decodeNext(&stream, &error));
      EXPECT_EQ(errno, length < 0 ? EINVAL : EOVERFLOW);
      EXPECT_NE(error.text[0], '\0');
      EXPECT_EQ(buffer.buf, pointer);
      EXPECT_EQ(buffer.allocd, capacity);
      EXPECT_LE(buffer.rpos, buffer.wpos);
      EXPECT_EQ(stream.reads, 1);
      EXPECT_TRUE(stream.nonBlocking);
    }
  }
}
