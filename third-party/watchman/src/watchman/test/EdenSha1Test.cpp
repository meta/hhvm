/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "watchman/watcher/EdenSha1.h"
#include <folly/portability/GTest.h>
#include <stddef.h>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include "watchman/query/FileResult.h"

using namespace watchman;

TEST(EdenSha1, preservesEveryBinaryByte) {
  const std::string hash{
      "\x00\x01\x7f\x80\xfe\xff\x02\x03\x04\x05"
      "\x06\x07\x08\x09\x0a\x0b\x0c\x0d\x00\xff",
      20};
  const FileResult::ContentHash expected{
      0x00, 0x01, 0x7f, 0x80, 0xfe, 0xff, 0x02, 0x03, 0x04, 0x05,
      0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x00, 0xff};
  EXPECT_EQ(parseEdenSha1(hash), expected);
}

TEST(EdenSha1, rejectsMalformedLengths) {
  for (size_t size : {0, 1, 19, 21, 64}) {
    SCOPED_TRACE(size);
    EXPECT_THROW(parseEdenSha1(std::string(size, 'a')), std::runtime_error);
  }
}
