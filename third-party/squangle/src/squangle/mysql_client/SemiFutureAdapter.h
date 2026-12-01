/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * All rights reserved.
 *
 * This source code is licensed under the BSD-style license found in the
 * LICENSE file in the root directory of this source tree.
 */

/*
 * toFuture is our interface for database operation using folly::Future.
 * It's completely compatible with the `Operation` interface, so to use
 * futures all you need is to pass the `Operation`.
 *
 */

#pragma once

#include "squangle/mysql_client/DbResult.h"

#include <folly/ExceptionWrapper.h>
#include <folly/futures/Future.h>

namespace facebook::common::mysql_client {

class ConnectOperation;
class QueryOperation;
class MultiQueryOperation;

using ConnectOperation_ptr = std::shared_ptr<ConnectOperation>;
using QueryOperation_ptr = std::shared_ptr<QueryOperation>;
using MultiQueryOperation_ptr = std::shared_ptr<MultiQueryOperation>;

// SemiFuture for ConnectOperation
[[nodiscard]] folly::SemiFuture<ConnectResult> toSemiFuture(
    const ConnectOperation_ptr& conn_op);

// SemiFuture for QueryOperation
[[nodiscard]] folly::SemiFuture<DbQueryResult> toSemiFuture(
    QueryOperation_ptr query_op);

// SemiFuture for MultiQueryOperation
[[nodiscard]] folly::SemiFuture<DbMultiQueryResult> toSemiFuture(
    MultiQueryOperation_ptr mquery_op);

// The result of toSemiFutureKeepingConnectionOnError(). `error` is empty when
// every statement succeeded. When the server rejected a statement and the
// connection is still usable, `result` holds the connection and the results
// of the statements before it, and `error` the QueryException for the
// rejected statement.
struct DbMultiQueryResultWithError {
  DbMultiQueryResult result;
  folly::exception_wrapper error;
};

// toSemiFuture(MultiQueryOperation_ptr), except that a statement the server
// rejects (MysqlException::isServerError()) does not fail the SemiFuture when
// the connection is still usable: the connection and the results of the
// statements before it are returned with the error, as the MySQL C API keeps
// them. Timeouts, cancellations and client errors such as a lost connection
// fail it, as in toSemiFuture(). The post-query callback runs only when every
// statement succeeded.
[[nodiscard]] folly::SemiFuture<DbMultiQueryResultWithError>
toSemiFutureKeepingConnectionOnError(MultiQueryOperation_ptr mquery_op);

} // namespace facebook::common::mysql_client
