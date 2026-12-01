/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * All rights reserved.
 *
 * This source code is licensed under the BSD-style license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include <folly/MoveWrapper.h>

#include "squangle/mysql_client/AsyncHelpers.h"
#include "squangle/mysql_client/ConnectOperation.h"
#include "squangle/mysql_client/Connection.h"
#include "squangle/mysql_client/MultiQueryOperation.h"
#include "squangle/mysql_client/Operation.h"
#include "squangle/mysql_client/QueryOperation.h"
#include "squangle/mysql_client/SemiFutureAdapter.h"

namespace facebook::common::mysql_client {

void handleConnectionCompletion(
    ConnectOperation& op,
    folly::Promise<ConnectResult>& promise) {
  auto conn = op.releaseConnection();
  if (op.ok()) {
    // succeeded, let's build the result
    promise.setValue(ConnectResult(
        std::move(conn),
        op.result(),
        op.getKey(),
        op.opElapsed(),
        op.attemptsMade()));
  } else {
    // failed - build the exception
    promise.setException(conn->client().exceptionBuilder().buildMysqlException(
        op.result(),
        op.mysql_errno(),
        op.mysql_error(),
        conn->getKey(),
        op.opElapsed()));
  }
}

folly::SemiFuture<ConnectResult> toSemiFuture(
    const ConnectOperation_ptr& conn_op) {
  folly::MoveWrapper<folly::Promise<ConnectResult>> promise;
  auto future = promise->getSemiFuture();

  conn_op->setCallback([promise](ConnectOperation& op) mutable {
    handleConnectionCompletion(op, *promise);
  });
  conn_op->run();
  return future;
}

template <typename ResultType, typename Operation, typename QueryResult>
void handleQueryCompletion(
    Operation& op,
    QueryResult query_result,
    QueryCallbackReason reason,
    folly::Promise<std::pair<ResultType, AsyncPostQueryCallback>>& promise) {
  auto conn = op.releaseConnection();
  // Make a copy of the connection key here because we move `conn` below.
  auto conn_key = conn->getKey();
  if (reason == QueryCallbackReason::Success) {
    ResultType result(
        std::move(query_result),
        op.numQueriesExecuted(),
        op.resultSize(),
        std::move(conn),
        op.result(),
        std::move(conn_key),
        op.opElapsed());
    promise.setValue(
        std::make_pair(std::move(result), op.stealPostQueryCallback()));
  } else {
    promise.setException(conn->client().exceptionBuilder().buildQueryException(
        op.numQueriesExecuted(),
        op.result(),
        op.mysql_errno(),
        op.mysql_error(),
        std::move(conn_key),
        op.opElapsed()));
  }
}

// handleQueryCompletion(), except that when the server rejected a statement and
// the connection is still usable, the promise gets the connection and the
// results of the statements before it with the error.
void handleMultiQueryCompletionKeepingConnection(
    MultiQueryOperation& op,
    std::vector<QueryResult> query_results,
    QueryCallbackReason reason,
    folly::Promise<
        std::pair<DbMultiQueryResultWithError, AsyncPostQueryCallback>>&
        promise) {
  auto conn = op.releaseConnection();
  auto conn_key = conn->getKey();
  folly::exception_wrapper error;
  AsyncPostQueryCallback post_query_callback;
  if (reason == QueryCallbackReason::Success) {
    post_query_callback = op.stealPostQueryCallback();
  } else {
    error = conn->client().exceptionBuilder().buildQueryException(
        op.numQueriesExecuted(),
        op.result(),
        op.mysql_errno(),
        op.mysql_error(),
        conn_key,
        op.opElapsed());
    // Only a statement the server rejected leaves the session as it was; a
    // timeout, a cancellation or a client error does not.
    const auto* mysql_exception = error.get_exception<MysqlException>();
    if (mysql_exception == nullptr || !mysql_exception->isServerError() ||
        !conn->ok()) {
      promise.setException(std::move(error));
      return;
    }
  }
  DbMultiQueryResult result(
      std::move(query_results),
      op.numQueriesExecuted(),
      op.resultSize(),
      std::move(conn),
      op.result(),
      std::move(conn_key),
      op.opElapsed());
  promise.setValue(
      std::make_pair(
          DbMultiQueryResultWithError{std::move(result), std::move(error)},
          std::move(post_query_callback)));
}

// Handle pre-query callbacks (if they exist)
template <typename Operation>
folly::SemiFuture<folly::Unit> handlePreQueryCallback(Operation& op) {
  // Use the pre-query callback if we have it, or else an empty SemiFuture
  auto optFut = op.callPreQueryCallback(op);
  if (optFut) {
    return std::move(*optFut);
  }

  return folly::makeSemiFuture(folly::unit);
}

// Handle setting up the promise, the callbacks when the query is finished and
// running the query
template <typename ResultType, typename Operation, typename Completion>
folly::SemiFuture<std::pair<ResultType, AsyncPostQueryCallback>> handleRunQuery(
    const std::shared_ptr<Operation>& op,
    Completion completion) {
  folly::MoveWrapper<
      folly::Promise<std::pair<ResultType, AsyncPostQueryCallback>>>
      promise;
  auto future = promise->getSemiFuture();

  op->chainCallback(resultAppender([promise, completion](
                                       Operation& op,
                                       auto query_result,
                                       QueryCallbackReason reason) mutable {
    completion(op, std::move(query_result), reason, *promise);
  }));
  op->run();
  return future;
}

// Handle running the post-query callbacks (if they exist).  The query result
// will be in the first field of the result pair while the callback will be in
// the second field of the pair.
template <typename ResultType>
folly::SemiFuture<ResultType> handlePostQueryCallback(
    std::pair<ResultType, AsyncPostQueryCallback>&& resultPair) {
  if (resultPair.second) {
    // If we have a callback set, wrap (and then unwrap) the
    // result to/from the callback's std::variant wrapper
    return resultPair.second(AsyncPostQueryResult(std::move(resultPair.first)))
        .deferValue([](AsyncPostQueryResult&& result) {
          return std::get<ResultType>(std::move(result));
        });
  }
  return folly::makeSemiFuture(std::move(resultPair.first));
}

// The post-query callback runs only when every statement succeeded.
folly::SemiFuture<DbMultiQueryResultWithError> handlePostQueryCallback(
    std::pair<DbMultiQueryResultWithError, AsyncPostQueryCallback>&&
        resultPair) {
  if (resultPair.first.error) {
    return folly::makeSemiFuture(std::move(resultPair.first));
  }
  return handlePostQueryCallback(
             std::make_pair(
                 std::move(resultPair.first.result),
                 std::move(resultPair.second)))
      .deferValue([](DbMultiQueryResult&& result) {
        return DbMultiQueryResultWithError{std::move(result), {}};
      });
}

// Convert the query operation into a semifuture, starting with the pre-query
// callbacks then the query then the post-query callbacks.
template <typename ResultType, typename Operation, typename Completion>
folly::SemiFuture<ResultType> toSemiFutureHelper(
    std::shared_ptr<Operation> op,
    Completion completion) {
  // Run pre-query callbacks
  auto sfut1 = handlePreQueryCallback<Operation>(*op);
  auto sfut2 = std::move(sfut1).deferValue([=](auto&& /* unused */) {
    return handleRunQuery<ResultType>(op, completion);
  });

  return std::move(sfut2).deferValue([op = std::move(op)](auto&& result) {
    // Pass `op` into this lambda to verify it's lifetime until we have handled
    // post query callbacks
    return handlePostQueryCallback(std::move(result));
  });
}

folly::SemiFuture<DbQueryResult> toSemiFuture(QueryOperation_ptr query_op) {
  return toSemiFutureHelper<DbQueryResult>(
      std::move(query_op),
      &handleQueryCompletion<DbQueryResult, QueryOperation, QueryResult>);
}

folly::SemiFuture<DbMultiQueryResult> toSemiFuture(
    MultiQueryOperation_ptr mquery_op) {
  return toSemiFutureHelper<DbMultiQueryResult>(
      std::move(mquery_op),
      &handleQueryCompletion<
          DbMultiQueryResult,
          MultiQueryOperation,
          std::vector<QueryResult>>);
}

folly::SemiFuture<DbMultiQueryResultWithError>
toSemiFutureKeepingConnectionOnError(MultiQueryOperation_ptr mquery_op) {
  return toSemiFutureHelper<DbMultiQueryResultWithError>(
      std::move(mquery_op), &handleMultiQueryCompletionKeepingConnection);
}

} // namespace facebook::common::mysql_client
