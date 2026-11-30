/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include <folly/portability/GTest.h>
#include <algorithm>
#include <string>
#include <vector>
#include "watchman/InMemoryView.h"
#include "watchman/query/GlobTree.h"
#include "watchman/query/Query.h"
#include "watchman/query/QueryExpr.h"
#include "watchman/query/eval.h"
#include "watchman/root/Root.h"
#include "watchman/test/lib/FakeFileSystem.h"
#include "watchman/test/lib/FakeWatcher.h"

namespace {

using namespace watchman;
using namespace std::chrono_literals;

// Crawls a root that contains a directory on another device, as a nested
// mount is, using `config` as the root's own configuration. Returns the names
// the crawl found.
std::vector<std::string> crawlRootWithNestedMount(const json_ref& config) {
  const w_string rootPath{FAKEFS_ROOT "root"};
  FakeFileSystem fs;
  fs.defineContents({FAKEFS_ROOT "root/dir/file.txt"});
  auto mount = fs.fakeDir();
  mount.dev = FakeFileSystem::kDefaultDev + 1;
  fs.addNode(FAKEFS_ROOT "root/mnt", mount);
  auto nested = fs.fakeFile();
  nested.dev = mount.dev;
  fs.addNode(FAKEFS_ROOT "root/mnt/nested.txt", nested);

  const Configuration rootConfig{config};
  auto watcher = std::make_shared<FakeWatcher>(fs);
  auto view = std::make_shared<InMemoryView>(fs, rootPath, rootConfig, watcher);
  auto& pending = view->unsafeAccessPendingFromWatcher();
  pending.lock()->ping();
  auto root = std::make_shared<Root>(
      fs, rootPath, "fs_type", w_string_to_json("{}"), rootConfig, view, [] {});

  InMemoryView::IoThreadState state{std::chrono::minutes(5)};
  EXPECT_EQ(
      InMemoryView::Continue::Continue,
      view->stepIoThread(root, state, pending));

  Query query;
  query.sync_timeout = 0ms;
  query.fieldList.add("name");
  const auto res = w_query_execute(&query, root, nullptr, nullptr);

  std::vector<std::string> names;
  names.reserve(res.resultsArray.results.size());
  for (const auto& result : res.resultsArray.results) {
    names.emplace_back(result.asString().view());
  }
  std::sort(names.begin(), names.end());
  return names;
}

TEST(CrawlOtherMountsTest, root_config_allows_crawling_other_mounts) {
  const std::vector<std::string> expected{
      "dir", "dir/file.txt", "mnt", "mnt/nested.txt"};
  EXPECT_EQ(
      expected,
      crawlRootWithNestedMount(
          json_object({{"allow_crawling_other_mounts", json_true()}})));
}

#ifndef _WIN32
// Windows recognizes other mounts by their ProjFS reparse tag rather than by
// device, which FakeFileSystem cannot express.
TEST(CrawlOtherMountsTest, other_mounts_are_not_crawled_by_default) {
  const std::vector<std::string> expected{"dir", "dir/file.txt", "mnt"};
  EXPECT_EQ(expected, crawlRootWithNestedMount(json_object()));
}
#endif

} // namespace
