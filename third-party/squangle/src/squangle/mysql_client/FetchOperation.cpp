/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * All rights reserved.
 *
 * This source code is licensed under the BSD-style license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include "squangle/mysql_client/FetchOperation.h"
#include "squangle/mysql_client/Connection.h"

#include <boost/polymorphic_cast.hpp>
#include <re2/re2.h>

namespace facebook::common::mysql_client {

FetchOperation::FetchOperation(
    std::unique_ptr<FetchOperationImpl> impl,
    std::vector<Query>&& queries)
    : FetchOperation(std::move(impl), MultiQuery(std::move(queries))) {}

FetchOperation::FetchOperation(
    std::unique_ptr<FetchOperationImpl> impl,
    MultiQuery&& multi_query)
    : queries_(std::move(multi_query)), impl_(std::move(impl)) {
  if (!impl_) {
    throw std::runtime_error("FetchOperationImpl is null");
  }

  impl_->setOperation(*this);
}

RowStream::RowStream(
    std::unique_ptr<InternalResult> mysql_query_result,
    std::unique_ptr<InternalRowMetadata> metadata)
    : mysql_query_result_(std::move(mysql_query_result)),
      row_fields_(std::make_shared<EphemeralRowFields>(std::move(metadata))) {}

EphemeralRow RowStream::consumeRow() {
  if (!current_row_.has_value()) {
    LOG(DFATAL) << "Illegal operation";
  }
  EphemeralRow eph_row(std::move(*current_row_));
  current_row_.reset();
  return eph_row;
}

bool RowStream::hasNext() {
  // Slurp needs to happen after `consumeRow` has been called.
  // Because it will move the buffer.
  slurp();
  // First iteration
  return current_row_.has_value();
}

bool RowStream::slurp() {
  CHECK_THROW(mysql_query_result_ != nullptr, db::OperationStateException);
  if (current_row_.has_value() || query_finished_) {
    return true;
  }
  auto [result, row] = mysql_query_result_->fetchRow();
  if (result == PENDING) {
    return false;
  }

  if (row == nullptr) {
    query_finished_ = true;
    return true;
  }
  current_row_.assign(EphemeralRow(std::move(row), row_fields_));
  query_result_size_ += current_row_->calculateRowLength();
  ++num_rows_seen_;
  return true;
}

void FetchOperationImpl::setFetchAction(FetchAction action) {
  if (isPaused()) {
    paused_action_ = action;
  } else {
    active_fetch_action_ = action;
  }
}

const MultiQuery& FetchOperationImpl::queries() const {
  return getOp().queries();
}

const InternalConnection& FetchOperationImpl::getInternalConnection() const {
  return conn().getInternalConnection();
}

std::string FetchOperationImpl::generateTimeoutError(
    std::string rowdata,
    Millis elapsed) const {
  auto cbDelay = client().callbackDelayAvg();
  bool stalled = cbDelay >= kCallbackDelayStallThreshold;

  std::vector<std::string> parts;
  parts.push_back(
      fmt::format(
          "[{}]({}) Query timed out",
          static_cast<uint16_t>(
              stalled ? SquangleErrno::SQ_ERRNO_QUERY_TIMEOUT_LOOP_STALLED
                      : SquangleErrno::SQ_ERRNO_QUERY_TIMEOUT),
          kErrorPrefix));

  parts.push_back(std::move(rowdata));
  parts.push_back(timeoutMessage(elapsed));
  if (stalled) {
    parts.push_back(threadOverloadMessage(cbDelay));
  }

  return folly::join(" ", parts);
}

void FetchOperationImpl::cancel() {
  // Free any allocated results before the connection is closed
  // We need to do this in the mysql_thread for async versions as the
  // mysql_thread _might_ be using that memory
  auto cancelFn = [&]() {
    current_row_stream_ = folly::none;
    OperationBase::cancel();
  };
  if (client().isInCorrectThread(true)) {
    cancelFn();
  } else {
    client().runInThread(std::move(cancelFn), true /*wait*/);
  }
}

uint64_t FetchOperationImpl::currentLastInsertId() const {
  CHECK_THROW(isStreamAccessAllowed(), db::OperationStateException);
  return current_last_insert_id_;
}

uint64_t FetchOperationImpl::currentAffectedRows() const {
  CHECK_THROW(isStreamAccessAllowed(), db::OperationStateException);
  return current_affected_rows_;
}

const std::string& FetchOperationImpl::currentRecvGtid() const {
  CHECK_THROW(isStreamAccessAllowed(), db::OperationStateException);
  return current_recv_gtid_;
}

const std::optional<std::string>& FetchOperationImpl::currentMysqlInfo() const {
  CHECK_THROW(isStreamAccessAllowed(), db::OperationStateException);
  return current_mysql_info_;
}

const std::optional<uint64_t> FetchOperationImpl::currentRowsMatched() const {
  CHECK_THROW(isStreamAccessAllowed(), db::OperationStateException);
  return current_rows_matched_;
}

std::optional<uint64_t> FetchOperationImpl::parseRowsMatchedFromMysqlInfo(
    const std::optional<std::string>& mysqlInfo) {
  if (!mysqlInfo || mysqlInfo->empty()) {
    return std::nullopt;
  }
  // MySQL emits ER_UPDATE_INFO with a signed long count.
  int64_t matched_count = 0;
  static const re2::RE2 rowsMatchedRegex("Rows matched: (\\d+)\\s+");
  if (re2::RE2::PartialMatch(*mysqlInfo, rowsMatchedRegex, &matched_count)) {
    return static_cast<uint64_t>(matched_count);
  }
  return std::nullopt;
}

const AttributeMap& FetchOperationImpl::currentRespAttrs() const {
  CHECK_THROW(isStreamAccessAllowed(), db::OperationStateException);
  return current_resp_attrs_;
}

DeferredAttributesFn FetchOperationImpl::currentDeferredRespAttrs() const {
  CHECK_THROW(isStreamAccessAllowed(), db::OperationStateException);
  return conn().getDeferredResponseAttributes();
}

unsigned int FetchOperationImpl::currentWarningsCount() const {
  CHECK_THROW(isStreamAccessAllowed(), db::OperationStateException);
  return current_warnings_count_;
}

RowStream* FetchOperationImpl::rowStream() {
  CHECK_THROW(isStreamAccessAllowed(), db::OperationStateException);
  return current_row_stream_.get_pointer();
}

AttributeMap FetchOperationImpl::readResponseAttributes() {
  return conn().getResponseAttributes();
}

bool FetchOperationImpl::renderQuery() {
  try {
    folly::fbstring prefix;
    if (callbacks_.render_prefix_callback_) {
      prefix = callbacks_.render_prefix_callback_();
    }
    rendered_query_ = queries().renderQuery(&getInternalConnection(), prefix);
    return true;
  } catch (std::invalid_argument& e) {
    getOp().setAsyncClientError(
        static_cast<uint16_t>(SquangleErrno::SQ_INVALID_API_USAGE),
        std::string("Unable to parse Query: ") + e.what());
    return false;
  }
}

bool FetchOperationImpl::usingChecksums() const {
  return use_checksum_ || conn().getConnectionOptions().getUseChecksum();
}

int FetchOperationImpl::setupQueryAttributes(InternalConnection& internalConn) {
  if (auto ret = internalConn.setQueryAttributes(getAttributes())) {
    getOp().setAsyncClientError(ret, "Failed to set query attributes");
    return ret;
  }

  if (usingChecksums()) {
    static const std::string kQueryChecksumKey = "checksum";
    if (auto ret = internalConn.setQueryAttribute(kQueryChecksumKey, "ON")) {
      getOp().setAsyncClientError(ret, "Failed to set checksum = ON");
      return ret;
    }
  }

  return 0;
}

void FetchOperationImpl::logQueryCompletion(
    OperationResult result,
    Duration maxThreadBlockTime,
    Duration totalThreadBlockTime) {
  auto& connection = conn();

  db::QueryLoggingData logging_data(
      getOp().getOperationType(),
      opElapsed(),
      getTimeout(),
      num_queries_executed_,
      rendered_query_,
      std::move(logging_funcs_),
      rows_received_,
      total_result_size_,
      connection.serverInfo(),
      no_index_used_,
      usingChecksums(),
      getAttributes(),
      std::move(current_resp_attrs_),
      maxThreadBlockTime,
      totalThreadBlockTime,
      was_slow_,
      current_warnings_count_,
      current_rows_matched_,
      current_affected_rows_);
  logging_data.deferred_response_attributes =
      connection.getDeferredResponseAttributes();
  logging_data.per_query_rows_received = std::move(per_query_rows_received_);
  logging_data.per_query_rows_affected = std::move(per_query_rows_affected_);
  logging_data.per_query_last_insert_id = std::move(per_query_last_insert_id_);
  logging_data.per_query_rows_matched = std::move(per_query_rows_matched_);
  logging_data.misc_tags = std::move(misc_tags_);
  // This reads the member directly and does not use currentRecvGtid(). That
  // accessor asserts that stream access is available, but completion does not
  // give this guarantee on all paths. The two reads above also use the member.
  logging_data.recv_gtid = current_recv_gtid_;

  if (result == OperationResult::Succeeded) {
    connection.resetLastActivityTime();
    client().logQuerySuccess(logging_data, connection);
  } else {
    auto reason = operationResultToFailureReason(result);
    client().logQueryFailure(
        logging_data, reason, mysql_errno(), mysql_error(), connection);
  }

  if (result != OperationResult::Succeeded) {
    getOp().notifyFailure(result);
  }

  // This frees the `Operation::wait()` call. It must come before the callback,
  // because the callback can release the connection and we can't notify after
  // that. A caller woken here can run before the callback does, so it must not
  // read anything the callback writes without its own synchronization.
  connection.notify();
  getOp().notifyOperationCompleted(result);
}

FetchOperation& FetchOperationImpl::getOp() const {
  DCHECK(op_);
  return *(boost::polymorphic_downcast<FetchOperation*>(op_));
}

folly::StringPiece FetchOperationImpl::toString(FetchAction action) {
  switch (action) {
    case FetchAction::StartQuery:
      return "StartQuery";
    case FetchAction::InitFetch:
      return "InitFetch";
    case FetchAction::Fetch:
      return "Fetch";
    case FetchAction::WaitForConsumer:
      return "WaitForConsumer";
    case FetchAction::CompleteQuery:
      return "CompleteQuery";
    case FetchAction::CompleteOperation:
      return "CompleteOperation";
  }
  LOG(DFATAL) << "unable to convert result to string: "
              << static_cast<int>(action);
  return "Unknown result";
}

} // namespace facebook::common::mysql_client
