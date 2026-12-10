/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <algorithm>
#include <stdexcept>
#include <string_view>
#include "watchman/query/FileResult.h"

namespace watchman {

inline FileResult::ContentHash parseEdenSha1(std::string_view hash) {
  FileResult::ContentHash result;
  if (hash.size() != result.size()) {
    throw std::runtime_error("Eden returned a SHA-1 with an invalid length");
  }
  std::copy(hash.begin(), hash.end(), result.begin());
  return result;
}

} // namespace watchman
