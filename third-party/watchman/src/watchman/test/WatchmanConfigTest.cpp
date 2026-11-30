/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "watchman/WatchmanConfig.h"
#include <folly/FileUtil.h>
#include <folly/Portability.h>
#include <folly/ScopeGuard.h>
#include <folly/portability/GTest.h>
#include <folly/portability/Stdlib.h>
#include <folly/testing/TestUtil.h>
#include <functional>
#include <string>
#include <utility>
#include "watchman/watchman_string.h"

namespace {
// Loads {"test_setting": 1} from a system config file, as the daemon does at
// startup, with no user config file in the way.
void loadConfigFile() {
  folly::test::TemporaryDirectory dir;
  const auto path = (dir.path() / "watchman.json").string();
  ASSERT_TRUE(
      folly::writeFile(std::string{R"({"test_setting": 1})"}, path.c_str()));

  const char* homeVar = folly::kIsWindows ? "USERPROFILE" : "HOME";
  const char* home = getenv(homeVar);
  const std::string oldHome = home ? home : "";
  setenv(homeVar, dir.path().string().c_str(), 1);
  setenv("WATCHMAN_CONFIG_FILE", path.c_str(), 1);
  SCOPE_EXIT {
    unsetenv("WATCHMAN_CONFIG_FILE");
    setenv(homeVar, oldHome.c_str(), 1);
  };
  cfg_load_global_config_file();
  ASSERT_FALSE(cfg_get_global_config_file_path().empty());
}
} // namespace

TEST(WatchmanConfig, reset_for_testing_removes_set_values) {
  const std::pair<const char*, std::function<void()>> sources[] = {
      {"cfg_set_global",
       [] { cfg_set_global("test_setting", json_integer(1)); }},
      {"config file", loadConfigFile},
  };
  for (const auto& [source, setUp] : sources) {
    SCOPED_TRACE(source);
    setUp();
    ASSERT_EQ(cfg_get_int("test_setting", 0), 1);

    cfg_reset_global_for_testing();

    EXPECT_FALSE(cfg_get_json("test_setting").has_value());
    EXPECT_TRUE(cfg_get_global_config_file_path().empty());
  }
}
