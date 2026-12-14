/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "watchman/PDU.h"
#include <folly/portability/GTest.h>
#include <cstdint>
#include <limits>

using namespace watchman;

TEST(PduBuffer, growsOrdinaryCapacity) {
  EXPECT_EQ(nextPduBufferCapacity(8192), 16384);
  EXPECT_EQ(nextPduBufferCapacity(16384), 32768);
}

TEST(PduBuffer, unrepresentableGrowthBoundary) {
  // FIXME: Growth must neither wrap to zero nor exceed the signed stream size.
  EXPECT_EQ(nextPduBufferCapacity(uint32_t{1} << 31), 0);
  EXPECT_GT(
      nextPduBufferCapacity(uint32_t{1} << 30),
      static_cast<uint32_t>(std::numeric_limits<int>::max()));
}
