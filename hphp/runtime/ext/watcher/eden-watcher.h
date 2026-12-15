// (c) Meta Platforms, Inc. and affiliates. Confidential and proprietary.

#pragma once

#include <folly/coro/Task.h>
#include <folly/json/dynamic.h>

#include <string>

namespace HPHP::Watcher {

folly::coro::Task<folly::dynamic> edenGetPosition(std::string socketPath,
                                                  std::string mountRoot);
folly::coro::Task<folly::dynamic> edenChangesSince(std::string socketPath,
                                                   std::string mountRoot,
                                                   std::string clock);

}  // namespace HPHP::Watcher
