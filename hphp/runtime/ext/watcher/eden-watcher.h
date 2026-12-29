// (c) Meta Platforms, Inc. and affiliates. Confidential and proprietary.

#pragma once

#include <folly/ExceptionWrapper.h>
#include <folly/coro/Task.h>
#include <folly/json/dynamic.h>

#include <string>

#include "eden/fs/service/gen-cpp2/eden_types.h"

namespace HPHP::Watcher {

folly::coro::movable_task<folly::dynamic> edenGetPosition(std::string socketPath,
                                                  std::string mountRoot);
folly::coro::movable_task<folly::dynamic> edenChangesSince(std::string socketPath,
                                                   std::string mountRoot,
                                                   std::string clock);

// New primitives return either {result: ...} or {error: ...}. Hashes are binary.
folly::coro::movable_task<folly::dynamic> edenGetJournalPosition(
    std::string socketPath, std::string mountRoot);
folly::coro::movable_task<folly::dynamic> edenChangesSinceV2(
    std::string socketPath,
    std::string mountRoot,
    folly::dynamic fromPosition,
    folly::dynamic options);
folly::coro::movable_task<folly::dynamic> edenScmStatusBetweenRevisions(
    std::string socketPath,
    std::string mountRoot,
    std::string oldCommit,
    std::string newCommit);
folly::coro::movable_task<folly::dynamic> edenWorkingCopyScmStatus(
    std::string socketPath, std::string mountRoot, std::string parentCommit);

folly::dynamic encodeEdenChangesSinceV2Result(
    const facebook::eden::ChangesSinceV2Result& result);
folly::dynamic encodeEdenWatcherError(const folly::exception_wrapper& error);

}  // namespace HPHP::Watcher
