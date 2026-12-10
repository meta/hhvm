/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "watchman/scm/Mercurial.h"
#include <folly/FileUtil.h>
#include <folly/ScopeGuard.h>
#include <folly/portability/GTest.h>
#include <folly/portability/Stdlib.h>
#include <folly/testing/TestUtil.h>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include "watchman/WatchmanConfig.h"

#ifndef _WIN32
#include <sys/stat.h>
#endif

using namespace std::chrono;

TEST(Mercurial, convertCommitDate) {
  auto date = watchman::Mercurial::convertCommitDate("1529420960.025200");
  auto result = duration_cast<seconds>(date.time_since_epoch()).count();
  auto expected = 1529420960;
  EXPECT_EQ(result, expected);
}

#ifndef _WIN32
TEST(Mercurial, mergeBaseRevisionOperand) {
  folly::test::TemporaryDirectory dir;
  const auto root = dir.path().string();
  const auto executable = root + "/fake-hg";
  const auto capture = root + "/args";
  std::filesystem::create_directory(root + "/.hg");
  ASSERT_TRUE(
      folly::writeFile(std::string{}, (root + "/.hg/dirstate").c_str()));
  ASSERT_TRUE(
      folly::writeFile(
          std::string{R"(#!/bin/sh
printf '%s\000' "$@" > "$WATCHMAN_TEST_HG_ARGS"
printf '%s' '0123456789012345678901234567890123456789'
)"},
          executable.c_str()));
  ASSERT_EQ(0, chmod(executable.c_str(), 0700));

  const char* hg = getenv("EDEN_HG_BINARY");
  const std::optional<std::string> oldHg =
      hg ? std::optional<std::string>{hg} : std::nullopt;
  const char* args = getenv("WATCHMAN_TEST_HG_ARGS");
  const std::optional<std::string> oldArgs =
      args ? std::optional<std::string>{args} : std::nullopt;
  SCOPE_EXIT {
    if (oldHg) {
      setenv("EDEN_HG_BINARY", oldHg->c_str(), 1);
    } else {
      unsetenv("EDEN_HG_BINARY");
    }
    if (oldArgs) {
      setenv("WATCHMAN_TEST_HG_ARGS", oldArgs->c_str(), 1);
    } else {
      unsetenv("WATCHMAN_TEST_HG_ARGS");
    }
    cfg_reset_global_for_testing();
  };
  ASSERT_EQ(0, setenv("EDEN_HG_BINARY", executable.c_str(), 1));
  ASSERT_EQ(0, setenv("WATCHMAN_TEST_HG_ARGS", capture.c_str(), 1));

  const std::pair<std::string, std::string> cases[] = {
      {"main", "ancestor(.,'main')"},
      {"remote/master", "ancestor(.,'remote/master')"},
      {"feature-name", "ancestor(.,'feature-name')"},
      {"with spaces", "ancestor(.,'with spaces')"},
      {"a?b", "ancestor(.,'a?b')"},
      {".", "ancestor(.,'.')"},
      {"tip", "ancestor(.,'tip')"},
      {"01234567", "ancestor(.,'01234567')"},
      {"0123456789012345678901234567890123456789",
       "ancestor(.,'0123456789012345678901234567890123456789')"},
      {"remote('tip','x')", R"(ancestor(.,'remote(\'tip\',\'x\')'))"},
      {R"(a'b\c)", R"(ancestor(.,'a\'b\\c'))"},
      {R"(with "quotes")", R"(ancestor(.,'with "quotes"'))"},
      {"\n\t\x7f", R"(ancestor(.,'\x0a\x09\x7f'))"},
      {"\xc3\xa9", R"(ancestor(.,'\xc3\xa9'))"},
      {std::string{"a\0b", 3}, R"(ancestor(.,'a\x00b'))"},
  };
  for (bool disableAutopull : {false, true}) {
    cfg_set_global("disable_hg_autopullcommits", json_boolean(disableAutopull));
    for (const auto& [input, revset] : cases) {
      SCOPED_TRACE(input);
      SCOPED_TRACE(disableAutopull);
      watchman::Mercurial scm(root, root);
      EXPECT_EQ(
          scm.mergeBaseWith(input).view(),
          "0123456789012345678901234567890123456789");
      std::string captured;
      ASSERT_TRUE(folly::readFile(capture.c_str(), captured));
      std::istringstream stream(captured);
      std::vector<std::string> actual;
      for (std::string arg; std::getline(stream, arg, '\0');) {
        actual.push_back(std::move(arg));
      }
      std::vector<std::string> expected{"log", "-T", "{node}", "-r", revset};
      if (disableAutopull) {
        expected.emplace_back("--config");
        expected.emplace_back("ui.autopullcommits=false");
      }
      EXPECT_EQ(actual, expected);
    }
  }
}
#endif
