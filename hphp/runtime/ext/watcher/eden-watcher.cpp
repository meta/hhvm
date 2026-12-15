// (c) Meta Platforms, Inc. and affiliates. Confidential and proprietary.

#include "hphp/runtime/ext/watcher/eden-watcher.h"

#include <fmt/core.h>
#include <folly/String.h>

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "eden/fs/facebook/notifications_client/EdenNotificationsClient.h"

namespace HPHP::Watcher {
namespace {

namespace fs = std::filesystem;
using namespace facebook::eden;
using folly::dynamic;
constexpr std::string_view kClockPrefix = "eden:";

template <typename T>
T parseInteger(std::string_view text) {
  T value{};
  if (!text.empty()) {
    const auto end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (ptr == end && ec == std::errc{}) {
      return value;
    }
  }
  throw std::invalid_argument("Invalid EdenFS journal clock");
}

JournalPosition decodeClock(std::string_view clock) {
  if (!clock.starts_with(kClockPrefix)) {
    throw std::invalid_argument("Expected an EdenFS journal clock");
  }
  clock.remove_prefix(kClockPrefix.size());
  const auto first = clock.find(':');
  const auto second =
      first == clock.npos ? clock.npos : clock.find(':', first + 1);
  if (second == clock.npos) {
    throw std::invalid_argument("Invalid EdenFS journal clock");
  }
  JournalPosition out;
  out.mountGeneration() = parseInteger<int64_t>(clock.substr(0, first));
  out.sequenceNumber() =
      parseInteger<uint64_t>(clock.substr(first + 1, second - first - 1));
  const auto hash = clock.substr(second + 1);
  if (!folly::unhexlify(folly::StringPiece{hash}, *out.snapshotHash())) {
    throw std::invalid_argument("Invalid EdenFS journal clock hash");
  }
  return out;
}

std::string encodeClock(const JournalPosition& position) {
  return fmt::format("{}{}:{}:{}",
                     kClockPrefix,
                     *position.mountGeneration(),
                     *position.sequenceNumber(),
                     folly::hexlify(*position.snapshotHash()));
}

std::string resolveMountRoot(const std::string& mountRoot) {
  if (mountRoot.find('\0') != std::string::npos ||
      !fs::path{mountRoot}.is_absolute()) {
    throw std::invalid_argument("Expected an absolute EdenFS mount root");
  }
  const auto path = fs::canonical(mountRoot);
  // Keep all returned paths in the same mount-relative coordinate system.
  if (path != fs::canonical(path / ".eden/root")) {
    throw std::invalid_argument(
        "Expected an EdenFS mount root, not a subdirectory");
  }
  return path.native();
}

folly::dynamic encodeSmall(const SmallChangeNotification& change) {
  const auto file = [](const char* kind, const auto& event) {
    return dynamic::object("kind", kind)("path", *event.path())(
        "file_type", static_cast<int>(*event.fileType()));
  };
  const auto rename = [](const char* kind, const auto& event) {
    return dynamic::object("kind", kind)("from", *event.from())(
        "to", *event.to())("file_type", static_cast<int>(*event.fileType()));
  };
  if (auto added = change.added()) return file("added", *added);
  if (auto modified = change.modified()) return file("modified", *modified);
  if (auto removed = change.removed()) return file("removed", *removed);
  if (auto renamed = change.renamed()) return rename("renamed", *renamed);
  if (auto replaced = change.replaced()) return rename("replaced", *replaced);
  throw std::runtime_error("Unknown EdenFS small change");
}

folly::dynamic encodeChange(const ChangeNotification& change) {
  if (auto small = change.smallChange()) {
    return encodeSmall(*small);
  }
  if (auto large = change.largeChange()) {
    if (auto dir = large->directoryRenamed()) {
      return dynamic::object("kind", "directory_renamed")("from", *dir->from())(
          "to", *dir->to());
    }
    if (auto commit = large->commitTransition()) {
      return dynamic::object("kind", "commit_transition")(
          "from", folly::hexlify(*commit->from()))(
          "to", folly::hexlify(*commit->to()));
    }
    if (auto lost = large->lostChanges()) {
      return dynamic::object("kind", "lost_changes")(
          "reason", static_cast<int>(*lost->reason()));
    }
  }
  if (auto state = change.stateChange()) {
    if (auto entered = state->stateEntered()) {
      return dynamic::object("kind", "state_entered")("name", *entered->name());
    }
    if (auto left = state->stateLeft()) {
      return dynamic::object("kind", "state_left")("name", *left->name());
    }
  }
  // Never advance a cursor past an event the extension cannot interpret.
  throw std::runtime_error("Unknown EdenFS journal change");
}

}  // namespace

folly::coro::Task<folly::dynamic> edenGetPosition(std::string socketPath,
                                                  std::string mountRoot) {
  auto root = resolveMountRoot(mountRoot);
  EdenNotificationsClient client{socketPath};
  co_return dynamic{
      encodeClock(co_await client.getJournalPosition(std::move(root)))};
}

folly::coro::Task<folly::dynamic> edenChangesSince(std::string socketPath,
                                                   std::string mountRoot,
                                                   std::string clock) {
  ChangesSinceV2Params params;
  params.fromPosition() = decodeClock(clock);
  params.mountPoint() = resolveMountRoot(mountRoot);
  params.includeVCSRoots() = true;
  params.includeStateChanges() = true;
  EdenNotificationsClient client{socketPath};
  const auto batch = co_await client.getChangesSince(std::move(params));
  auto changes = dynamic::array();
  for (const auto& change : *batch.changes()) {
    changes.push_back(encodeChange(change));
  }
  co_return dynamic::object("clock", encodeClock(*batch.toPosition()))(
      "changes", std::move(changes));
}

}  // namespace HPHP::Watcher
