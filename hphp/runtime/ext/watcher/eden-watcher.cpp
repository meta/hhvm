// (c) Meta Platforms, Inc. and affiliates. Confidential and proprietary.

#include "hphp/runtime/ext/watcher/eden-watcher.h"

#include <fmt/core.h>
#include <folly/String.h>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <initializer_list>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include <thrift/lib/cpp/TApplicationException.h>
#include <thrift/lib/cpp/protocol/TProtocolException.h>
#include <thrift/lib/cpp/transport/TTransportException.h>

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

void validateMountPoint(const std::string& mountRoot) {
  if (mountRoot.empty() || mountRoot.front() != '/' ||
      mountRoot.find('\0') != std::string::npos) {
    throw std::invalid_argument("Expected an absolute EdenFS mount root");
  }
}

void validateFields(
    const dynamic& value, std::initializer_list<std::string_view> fields) {
  if (!value.isObject()) {
    throw std::invalid_argument("Expected an EdenFS parameter dictionary");
  }
  for (const auto& [key, unused] : value.items()) {
    if (!key.isString() ||
        std::find(fields.begin(), fields.end(), key.getString()) == fields.end()) {
      throw std::invalid_argument("Unknown EdenFS query parameter");
    }
  }
}

JournalPosition decodePosition(const dynamic& value) {
  validateFields(value, {"mountGeneration", "sequenceNumber", "snapshotHash"});
  const auto* generation = value.get_ptr("mountGeneration");
  const auto* sequence = value.get_ptr("sequenceNumber");
  const auto* hash = value.get_ptr("snapshotHash");
  if (!generation || !generation->isInt() || !sequence || !sequence->isInt() ||
      !hash || !hash->isString()) {
    throw std::invalid_argument("Invalid EdenFS journal position");
  }
  JournalPosition result;
  result.mountGeneration() = generation->getInt();
  result.sequenceNumber() = static_cast<uint64_t>(sequence->getInt());
  result.snapshotHash() = hash->getString();
  return result;
}

dynamic encodePosition(const JournalPosition& position) {
  if (!apache::thrift::is_non_optional_field_set_manually_or_by_serializer(position.mountGeneration()) ||
      !apache::thrift::is_non_optional_field_set_manually_or_by_serializer(position.sequenceNumber()) ||
      !apache::thrift::is_non_optional_field_set_manually_or_by_serializer(position.snapshotHash())) {
    throw apache::thrift::protocol::TProtocolException(
        "EdenFS returned an incomplete journal position");
  }
  return dynamic::object("mountGeneration", *position.mountGeneration())(
      "sequenceNumber", static_cast<int64_t>(*position.sequenceNumber()))(
      "snapshotHash", *position.snapshotHash());
}

ChangesSinceV2Params queryParams(
    std::string mountRoot, const dynamic& position, const dynamic& options) {
  validateMountPoint(mountRoot);
  validateFields(options, {"root", "includedRoots", "excludedRoots",
                           "includedSuffixes", "excludedSuffixes"});
  ChangesSinceV2Params params;
  params.mountPoint() = std::move(mountRoot);
  params.fromPosition() = decodePosition(position);
  if (const auto* root = options.get_ptr("root")) {
    if (!root->isString()) {
      throw std::invalid_argument("Expected an EdenFS root string");
    }
    params.root() = root->getString();
  }
  const auto assign = [&](auto field, const char* name) {
    if (const auto* values = options.get_ptr(name)) {
      if (!values->isArray()) {
        throw std::invalid_argument("Expected an EdenFS string vector");
      }
      std::vector<std::string> strings;
      strings.reserve(values->size());
      for (const auto& value : *values) {
        if (!value.isString()) {
          throw std::invalid_argument("Expected an EdenFS string vector");
        }
        strings.push_back(value.getString());
      }
      field = std::move(strings);
    }
  };
  assign(params.includedRoots(), "includedRoots");
  assign(params.excludedRoots(), "excludedRoots");
  assign(params.includedSuffixes(), "includedSuffixes");
  assign(params.excludedSuffixes(), "excludedSuffixes");
  return params;
}

dynamic encodeRawChange(const ChangeNotification& change) {
  const auto file = [](const auto& event) {
    return dynamic::object("fileType", static_cast<int>(*event.fileType()))(
        "path", *event.path());
  };
  const auto rename = [](const auto& event) {
    return dynamic::object("fileType", static_cast<int>(*event.fileType()))(
        "from", *event.from())("to", *event.to());
  };
  if (auto small = change.smallChange()) {
    dynamic value = dynamic::object();
    if (auto added = small->added()) value["added"] = file(*added);
    else if (auto modified = small->modified()) value["modified"] = file(*modified);
    else if (auto removed = small->removed()) value["removed"] = file(*removed);
    else if (auto renamed = small->renamed()) value["renamed"] = rename(*renamed);
    else if (auto replaced = small->replaced()) value["replaced"] = rename(*replaced);
    return dynamic::object("smallChange", std::move(value));
  }
  if (auto large = change.largeChange()) {
    dynamic value = dynamic::object();
    if (auto commit = large->commitTransition()) {
      value["commitTransition"] =
          dynamic::object("from", *commit->from())("to", *commit->to());
    } else if (auto dir = large->directoryRenamed()) {
      value["directoryRenamed"] =
          dynamic::object("from", *dir->from())("to", *dir->to());
    } else if (auto lost = large->lostChanges()) {
      value["lostChanges"] =
          dynamic::object("reason", static_cast<int>(*lost->reason()));
    }
    return dynamic::object("largeChange", std::move(value));
  }
  if (auto state = change.stateChange()) {
    dynamic value = dynamic::object();
    if (auto entered = state->stateEntered()) {
      value["stateEntered"] = dynamic::object("name", *entered->name());
    } else if (auto left = state->stateLeft()) {
      value["stateLeft"] = dynamic::object("name", *left->name());
    }
    return dynamic::object("stateChange", std::move(value));
  }
  // An empty union is an unknown event, not a safely ignorable event.
  return dynamic::object();
}

dynamic encodeStatus(const ScmStatus& status) {
  dynamic entries = dynamic::object();
  dynamic errors = dynamic::object();
  auto entryPaths = dynamic::array();
  auto errorPaths = dynamic::array();
  for (const auto& [path, type] : *status.entries()) {
    entries[path] = static_cast<int>(type);
    entryPaths.push_back(path);
  }
  for (const auto& [path, error] : *status.errors()) {
    errors[path] = error;
    errorPaths.push_back(path);
  }
  // Dynamic objects do not promise map iteration order; keep it explicitly.
  return dynamic::object("entries", std::move(entries))("errors", std::move(errors))(
      "entryPaths", std::move(entryPaths))("errorPaths", std::move(errorPaths));
}

folly::coro::movable_task<dynamic> rawPosition(
    std::string socketPath, std::string mountRoot) {
  validateMountPoint(mountRoot);
  EdenNotificationsClient client{socketPath};
  co_return encodePosition(co_await client.getJournalPosition(std::move(mountRoot)));
}

folly::coro::movable_task<dynamic> rawChanges(
    std::string socketPath, std::string mountRoot, dynamic position, dynamic options) {
  auto params = queryParams(std::move(mountRoot), position, options);
  EdenNotificationsClient client{socketPath};
  const auto result = co_await client.getChangesSince(std::move(params));
  co_return encodeEdenChangesSinceV2Result(result);
}

folly::coro::movable_task<dynamic> rawStatusBetweenRevisions(
    std::string socketPath, std::string mountRoot, std::string oldCommit,
    std::string newCommit) {
  validateMountPoint(mountRoot);
  EdenNotificationsClient client{socketPath};
  co_return encodeStatus(co_await client.getScmStatusBetweenRevisions(
      std::move(mountRoot), std::move(oldCommit), std::move(newCommit)));
}

folly::coro::movable_task<dynamic> rawWorkingCopyStatus(
    std::string socketPath, std::string mountRoot, std::string parentCommit) {
  validateMountPoint(mountRoot);
  EdenNotificationsClient client{socketPath};
  co_return encodeStatus(co_await client.getWorkingCopyScmStatus(
      std::move(mountRoot), std::move(parentCommit)));
}

folly::coro::movable_task<dynamic> captureReply(folly::coro::movable_task<dynamic> task) {
  try {
    co_return dynamic::object("result", co_await std::move(task));
  } catch (...) {
    co_return dynamic::object(
        "error", encodeEdenWatcherError(folly::exception_wrapper{std::current_exception()}));
  }
}

}  // namespace

folly::coro::movable_task<folly::dynamic> edenGetPosition(std::string socketPath,
                                                  std::string mountRoot) {
  auto root = resolveMountRoot(mountRoot);
  EdenNotificationsClient client{socketPath};
  co_return dynamic{
      encodeClock(co_await client.getJournalPosition(std::move(root)))};
}

folly::coro::movable_task<folly::dynamic> edenChangesSince(std::string socketPath,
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

folly::dynamic encodeEdenChangesSinceV2Result(const ChangesSinceV2Result& result) {
  if (!apache::thrift::is_non_optional_field_set_manually_or_by_serializer(result.toPosition())) {
    throw apache::thrift::protocol::TProtocolException(
        "EdenFS changesSinceV2 returned no position");
  }
  auto changes = dynamic::array();
  for (const auto& change : *result.changes()) {
    changes.push_back(encodeRawChange(change));
  }
  return dynamic::object("toPosition", encodePosition(*result.toPosition()))(
      "changes", std::move(changes));
}

folly::dynamic encodeEdenWatcherError(const folly::exception_wrapper& error) {
  const auto what = error.what();
  dynamic result = dynamic::object("category", "internal")(
      "message", std::string{what.data(), what.size()});
  if (error.with_exception([&](const EdenError& eden) {
        result["category"] = "eden";
        result["message"] = *eden.message();
        if (apache::thrift::is_non_optional_field_set_manually_or_by_serializer(eden.errorType())) result["errorType"] = static_cast<int>(*eden.errorType());
        if (eden.errorCode()) result["errorCode"] = *eden.errorCode();
      })) {
    return result;
  }
  const auto set = [&](const char* category, const std::exception& value) {
    result["category"] = category;
    result["message"] = value.what();
  };
  if (error.with_exception([&](const apache::thrift::transport::TTransportException& e) {
        set("transport", e);
      }) ||
      error.with_exception([&](const apache::thrift::protocol::TProtocolException& e) {
        set("protocol", e);
      }) ||
      error.with_exception([&](const apache::thrift::TApplicationException& e) {
        set("application", e);
      }) ||
      error.with_exception([&](const std::invalid_argument& e) { set("argument", e); }) ||
      error.with_exception([&](const folly::OperationCancelled& e) { set("cancelled", e); })) {
    return result;
  }
  return result;
}

folly::coro::movable_task<folly::dynamic> edenGetJournalPosition(
    std::string socketPath, std::string mountRoot) {
  return captureReply(rawPosition(std::move(socketPath), std::move(mountRoot)));
}

folly::coro::movable_task<folly::dynamic> edenChangesSinceV2(
    std::string socketPath, std::string mountRoot, dynamic fromPosition, dynamic options) {
  return captureReply(rawChanges(std::move(socketPath), std::move(mountRoot),
                                std::move(fromPosition), std::move(options)));
}

folly::coro::movable_task<folly::dynamic> edenScmStatusBetweenRevisions(
    std::string socketPath, std::string mountRoot, std::string oldCommit,
    std::string newCommit) {
  return captureReply(rawStatusBetweenRevisions(
      std::move(socketPath), std::move(mountRoot), std::move(oldCommit), std::move(newCommit)));
}

folly::coro::movable_task<folly::dynamic> edenWorkingCopyScmStatus(
    std::string socketPath, std::string mountRoot, std::string parentCommit) {
  return captureReply(rawWorkingCopyStatus(
      std::move(socketPath), std::move(mountRoot), std::move(parentCommit)));
}

}  // namespace HPHP::Watcher
