// (c) Meta Platforms, Inc. and affiliates. Confidential and proprietary.

#include "hphp/runtime/ext/watcher/eden-watcher.h"

#include <folly/SocketAddress.h>
#include <folly/coro/BlockingWait.h>
#include <folly/coro/Collect.h>
#include <folly/coro/Timeout.h>
#include <folly/portability/GTest.h>
#include <folly/testing/TestUtil.h>
#include <thrift/lib/cpp/TApplicationException.h>
#include <thrift/lib/cpp/protocol/TProtocolException.h>
#include <thrift/lib/cpp/transport/TTransportException.h>
#include <thrift/lib/cpp2/util/ScopedServerInterfaceThread.h>

#include <atomic>

#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "eden/fs/service/gen-cpp2/StreamingEdenService.h"

namespace HPHP::Watcher {
namespace {

using namespace facebook::eden;
using namespace std::chrono_literals;
using folly::dynamic;
namespace fs = std::filesystem;

JournalPosition startPosition() {
  JournalPosition position;
  position.mountGeneration() = -3;
  position.sequenceNumber() = 17;
  position.snapshotHash() = std::string{"\x00\xff", 2};
  return position;
}

struct Handler final : apache::thrift::ServiceHandler<StreamingEdenService> {
  explicit Handler(std::string mount, bool truncated = false)
      : mount_{std::move(mount)}, truncated_{truncated} {}

  void getCurrentJournalPosition(JournalPosition& result,
                                 std::unique_ptr<std::string> mount) override {
    if (*mount != mount_) {
      EdenError error;
      error.errorType() = EdenErrorType::POSIX_ERROR;
      error.errorCode() = 2;
      error.message() = "not an EdenFS mount";
      throw error;
    }
    result = startPosition();
  }

  void sync_changesSinceV2(
      ChangesSinceV2Result& result,
      std::unique_ptr<ChangesSinceV2Params> params) override {
    EXPECT_EQ(*params->mountPoint(), mount_);
    EXPECT_EQ(*params->fromPosition(), startPosition());
    if (!expectedQueries.empty()) {
      bool matched = false;
      for (size_t i = 0; i < expectedQueries.size(); ++i) {
        if (*params == expectedQueries[i]) {
          matched = true;
          result.toPosition() = startPosition();
          result.toPosition()->mountGeneration() = rawGeneration;
          result.toPosition()->sequenceNumber() = 22 + i;
          result.changes() = rawChanges;
          break;
        }
      }
      EXPECT_TRUE(matched);
      EXPECT_FALSE(params->includeVCSRoots().value_or(false));
      EXPECT_FALSE(params->includeStateChanges().value_or(false));
      return;
    }
    EXPECT_FALSE(params->root());
    EXPECT_FALSE(params->includedRoots());
    EXPECT_FALSE(params->excludedRoots());
    EXPECT_FALSE(params->includedSuffixes());
    EXPECT_FALSE(params->excludedSuffixes());
    EXPECT_TRUE(params->includeVCSRoots().value_or(false));
    EXPECT_TRUE(params->includeStateChanges().value_or(false));
    result.toPosition() = startPosition();
    result.toPosition()->sequenceNumber() = 22;
    if (truncated_) {
      auto& lost = result.changes()
                       ->emplace_back()
                       .largeChange()
                       .emplace()
                       .lostChanges()
                       .emplace();
      lost.reason() = LostChangesReason::JOURNAL_TRUNCATED;
      return;
    }

    auto& dir = result.changes()
                    ->emplace_back()
                    .largeChange()
                    .emplace()
                    .directoryRenamed()
                    .emplace();
    dir.from() = "src";
    dir.to() = "moved";
    auto& file = result.changes()
                     ->emplace_back()
                     .smallChange()
                     .emplace()
                     .added()
                     .emplace();
    file.path() = "outside/\xff.php";
    file.fileType() = Dtype::REGULAR;
  }

  void getCurrentSnapshotInfo(
      GetCurrentSnapshotInfoResponse& result,
      std::unique_ptr<GetCurrentSnapshotInfoRequest> params) override {
    EXPECT_EQ(*params->mountId()->mountPoint(), mount_);
    ++snapshotCalls;
    if (fid) result.fid() = *fid;
  }

  void sync_getScmStatusV2(
      GetScmStatusResult& result,
      std::unique_ptr<GetScmStatusParams> params) override {
    EXPECT_EQ(*params->mountPoint(), mount_);
    EXPECT_EQ(*params->commit(), parentCommit);
    EXPECT_FALSE(*params->listIgnored());
    if (fid) {
      EXPECT_TRUE(params->rootIdOptions());
      if (params->rootIdOptions()) {
        EXPECT_EQ(params->rootIdOptions()->fid().value_or(""), *fid);
      }
    } else {
      EXPECT_FALSE(params->rootIdOptions());
    }
    ++statusCalls;
    result.status() = scmStatus;
    result.version() = "test-daemon";
  }

  void sync_getScmStatusBetweenRevisions(
      ScmStatus& result,
      std::unique_ptr<std::string> mount,
      std::unique_ptr<std::string> oldRevision,
      std::unique_ptr<std::string> newRevision) override {
    EXPECT_EQ(*mount, mount_);
    EXPECT_EQ(*oldRevision, oldCommit);
    EXPECT_EQ(*newRevision, newCommit);
    ++statusCalls;
    result = scmStatus;
  }

  std::vector<ChangesSinceV2Params> expectedQueries;
  int64_t rawGeneration{-3};
  std::vector<ChangeNotification> rawChanges;
  ScmStatus scmStatus;
  std::optional<std::string> fid{"active-filter"};
  std::string parentCommit = std::string(20, 'b');
  std::string oldCommit = std::string(20, 'a');
  std::string newCommit = std::string(20, 'b');
  std::atomic<int> snapshotCalls{0};
  std::atomic<int> statusCalls{0};

 private:
  std::string mount_;
  bool truncated_;
};

struct EdenWatcherTest : testing::Test {
  EdenWatcherTest() {
    fs::create_directories(mount / ".eden");
    fs::create_symlink(mount, mount / ".eden/root");
    fs::create_directory(mount / "src");
    fs::create_directory_symlink(mount / ".eden", mount / "src/.eden");
  }

  folly::test::TemporaryDirectory temp;
  const fs::path mount = fs::canonical(temp.path()) / "mount";
  const std::string socket = (temp.path() / "eden.sock").native();
};

TEST_F(EdenWatcherTest, MountWideQueryPreservesOrderAndBinaryPaths) {
  apache::thrift::ScopedServerInterfaceThread server{
      std::make_shared<Handler>(mount.native()),
      folly::SocketAddress::makeFromPath(socket)};

  const auto clock = folly::coro::blockingWait(
      folly::coro::timeout(edenGetPosition(socket, mount.native()), 10s));
  EXPECT_EQ(clock, "eden:-3:17:00ff");
  const auto result = folly::coro::blockingWait(folly::coro::timeout(
      edenChangesSince(socket, mount.native(), clock.asString()), 10s));
  const dynamic expected = dynamic::object("clock", "eden:-3:22:00ff")(
      "changes",
      dynamic::array(dynamic::object("kind", "directory_renamed")(
                         "from", "src")("to", "moved"),
                     dynamic::object("kind", "added")(
                         "path", "outside/\xff.php")("file_type", 8)));
  EXPECT_EQ(result, expected);
}

TEST_F(EdenWatcherTest, JournalTruncationPreservesLostEventAndReturnedClock) {
  apache::thrift::ScopedServerInterfaceThread server{
      std::make_shared<Handler>(mount.native(), true),
      folly::SocketAddress::makeFromPath(socket)};
  const auto result = folly::coro::blockingWait(folly::coro::timeout(
      edenChangesSince(socket, mount.native(), "eden:-3:17:00ff"), 10s));
  const dynamic expected = dynamic::object("clock", "eden:-3:22:00ff")(
      "changes",
      dynamic::array(dynamic::object("kind", "lost_changes")("reason", 2)));
  EXPECT_EQ(result, expected);
}

TEST_F(EdenWatcherTest, RejectsSubdirectoryAndWatchmanClockBeforeConnecting) {
  EXPECT_THROW(folly::coro::blockingWait(
                   edenGetPosition(socket, (mount / "src").native())),
               std::invalid_argument);
  EXPECT_THROW(folly::coro::blockingWait(
                   edenChangesSince(socket, mount.native(), "since:c:1:1:1:1")),
               std::invalid_argument);
}

dynamic rawPositionValue(int64_t sequence = 17, int64_t generation = -3) {
  return dynamic::object("mountGeneration", generation)("sequenceNumber", sequence)(
      "snapshotHash", std::string{"\x00\xff", 2});
}

ChangesSinceV2Params expectedQuery(
    const std::string& mount, const dynamic& options) {
  ChangesSinceV2Params params;
  params.mountPoint() = mount;
  params.fromPosition() = startPosition();
  if (auto* root = options.get_ptr("root")) params.root() = root->asString();
  if (auto* roots = options.get_ptr("includedRoots")) {
    std::vector<std::string> values;
    for (auto& value : *roots) values.push_back(value.asString());
    params.includedRoots() = std::move(values);
  }
  if (auto* roots = options.get_ptr("excludedRoots")) {
    std::vector<std::string> values;
    for (auto& value : *roots) values.push_back(value.asString());
    params.excludedRoots() = std::move(values);
  }
  if (auto* suffixes = options.get_ptr("includedSuffixes")) {
    std::vector<std::string> values;
    for (auto& value : *suffixes) values.push_back(value.asString());
    params.includedSuffixes() = std::move(values);
  }
  if (auto* suffixes = options.get_ptr("excludedSuffixes")) {
    std::vector<std::string> values;
    for (auto& value : *suffixes) values.push_back(value.asString());
    params.excludedSuffixes() = std::move(values);
  }
  return params;
}

TEST_F(EdenWatcherTest, RawPositionAndConcurrentFilteredQueries) {
  auto handler = std::make_shared<Handler>(mount.native());
  const dynamic options = dynamic::object("root", "www")(
      "includedRoots", dynamic::array("flib", "PACKAGES.toml"))(
      "excludedRoots", dynamic::array("third-party"))(
      "includedSuffixes", dynamic::array(".pHp", ".PHP", ".php", "www/PACKAGES.toml"))(
      "excludedSuffixes", dynamic::array(".tmp.php"));
  const dynamic dotslash = dynamic::object("root", "www")(
      "includedRoots", dynamic::array("scripts/__dotslash_builder__"));
  handler->expectedQueries = {expectedQuery(mount.native(), options),
                              expectedQuery(mount.native(), dotslash)};
  apache::thrift::ScopedServerInterfaceThread server{
      handler, folly::SocketAddress::makeFromPath(socket)};
  const auto position = folly::coro::blockingWait(
      folly::coro::timeout(edenGetJournalPosition(socket, mount.native()), 10s));
  const dynamic expectedPosition = dynamic::object("result", rawPositionValue());
  EXPECT_EQ(position, expectedPosition);
  auto results = folly::coro::blockingWait(folly::coro::timeout(
      folly::coro::collectAll(
          edenChangesSinceV2(socket, mount.native(), rawPositionValue(), options),
          edenChangesSinceV2(socket, mount.native(), rawPositionValue(), dotslash)), 10s));
  const auto empty = dynamic::array();
  const dynamic expectedMain = dynamic::object("result",
      dynamic::object("toPosition", rawPositionValue(22))("changes", empty));
  const dynamic expectedDotslash = dynamic::object("result",
      dynamic::object("toPosition", rawPositionValue(23))("changes", empty));
  EXPECT_EQ(std::get<0>(results), expectedMain);
  EXPECT_EQ(std::get<1>(results), expectedDotslash);
}

TEST_F(EdenWatcherTest, RawChangesKeepThriftFieldsAndUnknownUnions) {
  auto handler = std::make_shared<Handler>(mount.native());
  handler->expectedQueries = {expectedQuery(mount.native(), dynamic::object())};
  auto& changes = handler->rawChanges;
  auto& added = changes.emplace_back().smallChange().emplace().added().emplace();
  added.fileType() = Dtype::REGULAR; added.path() = "z/\xff.php";
  auto& modified = changes.emplace_back().smallChange().emplace().modified().emplace();
  modified.fileType() = Dtype::REGULAR; modified.path() = "a.php";
  auto& removed = changes.emplace_back().smallChange().emplace().removed().emplace();
  removed.fileType() = Dtype::DIR; removed.path() = "removed-dir";
  auto& renamed = changes.emplace_back().smallChange().emplace().renamed().emplace();
  renamed.fileType() = Dtype::DIR; renamed.from() = "src"; renamed.to() = "moved";
  auto& replaced = changes.emplace_back().smallChange().emplace().replaced().emplace();
  replaced.fileType() = Dtype::DIR; replaced.from() = "old"; replaced.to() = "existing";
  auto& commit = changes.emplace_back().largeChange().emplace().commitTransition().emplace();
  commit.from() = std::string(20, '\x11'); commit.to() = std::string(20, '\x22');
  auto& dir = changes.emplace_back().largeChange().emplace().directoryRenamed().emplace();
  dir.from() = "parent"; dir.to() = "moved-parent";
  auto& entered = changes.emplace_back().stateChange().emplace().stateEntered().emplace();
  entered.name() = "checkout";
  auto& left = changes.emplace_back().stateChange().emplace().stateLeft().emplace();
  left.name() = "checkout";
  changes.emplace_back().smallChange().emplace();
  changes.emplace_back();
  apache::thrift::ScopedServerInterfaceThread server{
      handler, folly::SocketAddress::makeFromPath(socket)};
  const auto result = folly::coro::blockingWait(folly::coro::timeout(
      edenChangesSinceV2(socket, mount.native(), rawPositionValue(), dynamic::object()), 10s));
  const dynamic expected = dynamic::object("result", dynamic::object(
      "toPosition", rawPositionValue(22))("changes", dynamic::array(
      dynamic::object("smallChange", dynamic::object("added", dynamic::object("fileType", 8)("path", "z/\xff.php"))),
      dynamic::object("smallChange", dynamic::object("modified", dynamic::object("fileType", 8)("path", "a.php"))),
      dynamic::object("smallChange", dynamic::object("removed", dynamic::object("fileType", 4)("path", "removed-dir"))),
      dynamic::object("smallChange", dynamic::object("renamed", dynamic::object("fileType", 4)("from", "src")("to", "moved"))),
      dynamic::object("smallChange", dynamic::object("replaced", dynamic::object("fileType", 4)("from", "old")("to", "existing"))),
      dynamic::object("largeChange", dynamic::object("commitTransition", dynamic::object("from", std::string(20, '\x11'))("to", std::string(20, '\x22')))),
      dynamic::object("largeChange", dynamic::object("directoryRenamed", dynamic::object("from", "parent")("to", "moved-parent"))),
      dynamic::object("stateChange", dynamic::object("stateEntered", dynamic::object("name", "checkout"))),
      dynamic::object("stateChange", dynamic::object("stateLeft", dynamic::object("name", "checkout"))),
      dynamic::object("smallChange", dynamic::object()),
      dynamic::object())));
  EXPECT_EQ(result, expected);
}

TEST_F(EdenWatcherTest, RawLostChangesPreserveRestartGeneration) {
  auto handler = std::make_shared<Handler>(mount.native());
  handler->expectedQueries = {expectedQuery(mount.native(), dynamic::object())};
  handler->rawGeneration = 41;
  auto& lost = handler->rawChanges.emplace_back().largeChange().emplace().lostChanges().emplace();
  lost.reason() = LostChangesReason::EDENFS_REMOUNTED;
  apache::thrift::ScopedServerInterfaceThread server{
      handler, folly::SocketAddress::makeFromPath(socket)};
  const auto result = folly::coro::blockingWait(folly::coro::timeout(
      edenChangesSinceV2(socket, mount.native(), rawPositionValue(), dynamic::object()), 10s));
  const dynamic expected = dynamic::object("result", dynamic::object("toPosition", rawPositionValue(22, 41))(
      "changes", dynamic::array(dynamic::object("largeChange",
          dynamic::object("lostChanges", dynamic::object("reason", 1))))));
  EXPECT_EQ(result, expected);
}

TEST_F(EdenWatcherTest, ScmStatusesPreserveErrorsAndActiveFilter) {
  for (bool filtered : {true, false}) {
    auto handler = std::make_shared<Handler>(mount.native());
    if (!filtered) handler->fid.reset();
    (*handler->scmStatus.entries())["www/a.php"] = ScmFileStatus::MODIFIED;
    (*handler->scmStatus.entries())["www/z/\xff.php"] = ScmFileStatus::ADDED;
    (*handler->scmStatus.errors())["www/missing-tree"] = "tree fetch failed";
    const auto testSocket = socket + (filtered ? ".filtered" : ".unfiltered");
    apache::thrift::ScopedServerInterfaceThread server{
        handler, folly::SocketAddress::makeFromPath(testSocket)};
    const auto result = folly::coro::blockingWait(folly::coro::timeout(
        edenWorkingCopyScmStatus(testSocket, mount.native(), handler->parentCommit), 10s));
    const dynamic expected = dynamic::object("result", dynamic::object(
        "entries", dynamic::object("www/a.php", 1)("www/z/\xff.php", 0))(
        "errors", dynamic::object("www/missing-tree", "tree fetch failed"))(
        "entryPaths", dynamic::array("www/a.php", "www/z/\xff.php"))(
        "errorPaths", dynamic::array("www/missing-tree")));
    EXPECT_EQ(result, expected);
    EXPECT_EQ(handler->snapshotCalls, 1);
    EXPECT_EQ(handler->statusCalls, 1);
    const auto binaryBetween = folly::coro::blockingWait(folly::coro::timeout(
        edenScmStatusBetweenRevisions(testSocket, mount.native(), handler->oldCommit,
                                     handler->newCommit), 10s));
    EXPECT_EQ(binaryBetween, expected);
    handler->oldCommit = std::string(40, 'a');
    const auto between = folly::coro::blockingWait(folly::coro::timeout(
        edenScmStatusBetweenRevisions(testSocket, mount.native(), handler->oldCommit,
                                     handler->newCommit), 10s));
    EXPECT_EQ(between, expected);
    EXPECT_EQ(handler->statusCalls, 3);
  }
}

TEST_F(EdenWatcherTest, MissingResponsePositionFailsClosed) {
  ChangesSinceV2Result missingPosition;
  EXPECT_THROW(encodeEdenChangesSinceV2Result(missingPosition),
               apache::thrift::protocol::TProtocolException);
  missingPosition.toPosition().emplace().mountGeneration() = -3;
  missingPosition.toPosition()->sequenceNumber() = 17;
  EXPECT_THROW(encodeEdenChangesSinceV2Result(missingPosition),
               apache::thrift::protocol::TProtocolException);
}

TEST_F(EdenWatcherTest, StructuredErrorsKeepFallbackCategories) {
  EdenError eden;
  eden.errorType() = EdenErrorType::CHECKOUT_IN_PROGRESS;
  eden.errorCode() = 16;
  eden.message() = "checkout is busy";
  const auto typed = encodeEdenWatcherError(
      folly::make_exception_wrapper<EdenError>(eden));
  const dynamic expectedEden = dynamic::object("category", "eden")("message", "checkout is busy")(
      "errorType", static_cast<int>(EdenErrorType::CHECKOUT_IN_PROGRESS))("errorCode", 16);
  EXPECT_EQ(typed, expectedEden);
  const auto transport = encodeEdenWatcherError(
      folly::make_exception_wrapper<apache::thrift::transport::TTransportException>("socket closed"));
  EXPECT_EQ(transport["category"], "transport");
  EXPECT_EQ(transport["message"], "socket closed");
  const auto protocol = encodeEdenWatcherError(
      folly::make_exception_wrapper<apache::thrift::protocol::TProtocolException>("Bad protocol id"));
  EXPECT_EQ(protocol["category"], "protocol");
  EXPECT_EQ(protocol["message"], "Bad protocol id");
  const auto application = encodeEdenWatcherError(
      folly::make_exception_wrapper<apache::thrift::TApplicationException>("Manifest node could not be found"));
  EXPECT_EQ(application["category"], "application");
  EXPECT_EQ(application["message"], "Manifest node could not be found");

  apache::thrift::ScopedServerInterfaceThread server{
      std::make_shared<Handler>(mount.native()), folly::SocketAddress::makeFromPath(socket)};
  const auto mismatch = folly::coro::blockingWait(folly::coro::timeout(
      edenGetJournalPosition(socket, (mount / "src").native()), 10s));
  const dynamic expectedMismatch = dynamic::object("error", dynamic::object("category", "eden")(
      "message", "not an EdenFS mount")("errorType", static_cast<int>(EdenErrorType::POSIX_ERROR))(
      "errorCode", 2));
  EXPECT_EQ(mismatch, expectedMismatch);
}

}  // namespace
}  // namespace HPHP::Watcher
