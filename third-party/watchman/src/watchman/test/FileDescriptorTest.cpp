/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "watchman/fs/FileDescriptor.h"

#include <folly/portability/GTest.h>
#include "watchman/fs/Pipe.h"

using namespace watchman;

TEST(FileDescriptor, self_move_assignment_keeps_descriptor_usable) {
  Pipe pipe;
  const auto fdBefore = pipe.write.system_handle();

  auto& alias = pipe.write;
  pipe.write = std::move(alias);

  EXPECT_EQ(fdBefore, pipe.write.system_handle());
  const char byte = 'x';
  auto written = pipe.write.write(&byte, 1);
  ASSERT_TRUE(written.hasValue());
  EXPECT_EQ(1, written.value());

  char received = 0;
  auto read = pipe.read.read(&received, 1);
  ASSERT_TRUE(read.hasValue());
  EXPECT_EQ(1, read.value());
  EXPECT_EQ(byte, received);
}
