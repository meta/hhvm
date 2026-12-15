// (c) Meta Platforms, Inc. and affiliates. Confidential and proprietary.

#include "hphp/runtime/ext/watcher/eden-watcher.h"

#include <folly/SocketAddress.h>
#include <folly/coro/BlockingWait.h>
#include <folly/coro/Timeout.h>
#include <folly/portability/GTest.h>
#include <folly/testing/TestUtil.h>
#include <thrift/lib/cpp2/util/ScopedServerInterfaceThread.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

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
    EXPECT_EQ(*mount, mount_);
    result = startPosition();
  }

  void sync_changesSinceV2(
      ChangesSinceV2Result& result,
      std::unique_ptr<ChangesSinceV2Params> params) override {
    EXPECT_EQ(*params->mountPoint(), mount_);
    EXPECT_EQ(*params->fromPosition(), startPosition());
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

}  // namespace
}  // namespace HPHP::Watcher
