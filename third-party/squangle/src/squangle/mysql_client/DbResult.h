/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * All rights reserved.
 *
 * This source code is licensed under the BSD-style license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <folly/Exception.h>
#include <folly/ExceptionWrapper.h>

#include "squangle/base/Base.h"
#include "squangle/base/ConnectionKey.h"
#include "squangle/base/ExceptionUtil.h"
#include "squangle/mysql_client/Row.h"

namespace facebook::common::mysql_client {

enum class OperationResult;

// Basic info about the Operation and connection info, everything that is
// common between failure and success should come here.
class OperationResultBase {
 public:
  OperationResultBase(
      std::shared_ptr<const ConnectionKey> conn_key,
      Duration elapsed_time)
      : conn_key_(std::move(conn_key)), elapsed_time_(elapsed_time) {}
  virtual ~OperationResultBase() = default;

  // not copyable
  OperationResultBase(const OperationResultBase&) = default;
  OperationResultBase& operator=(const OperationResultBase&) = default;

  // moveable
  OperationResultBase(OperationResultBase&&) = default;
  OperationResultBase& operator=(OperationResultBase&&) = default;

  std::shared_ptr<const ConnectionKey> getConnectionKey() const {
    return conn_key_;
  }

  Duration elapsed() const {
    return elapsed_time_;
  }

 private:
  std::shared_ptr<const ConnectionKey> conn_key_;
  Duration elapsed_time_;
};

// This exception represents a basic mysql error, either during a connection
// opening or querying, when it times out or a mysql error happened
// (invalid host or query, disconnected during query, etc)
class MysqlException : public db::Exception, public OperationResultBase {
 public:
  MysqlException(
      OperationResult failure_type,
      unsigned int mysql_errno,
      const std::string& mysql_error,
      std::shared_ptr<const ConnectionKey> conn_key,
      Duration elapsed_time);

  unsigned int mysql_errno() const {
    return mysql_errno_;
  }
  const std::string& mysql_error() const {
    return mysql_error_;
  }

  // Returns the type of error occurred:
  // Cancelled: query it was cancelled by the client or user
  // Failed: generally a mysql error happened during the query,
  // more details will be in `mysql_errno`
  // Timeout: query timed out and the client timer was triggered
  OperationResult failureType() const {
    return failure_type_;
  }

  // Whether the server returned this error, as when it rejects a statement.
  // Timeouts, cancellations and client errors (CR_*), such as a lost
  // connection or a read timeout on the sync client, are not server errors.
  bool isServerError() const;

 private:
  OperationResult failure_type_;

  unsigned int mysql_errno_;
  std::string mysql_error_;
};

// This exception represents a Query error, when it times out or a
// mysql error happened (invalid query, disconnected during query, etc)
class QueryException : virtual public MysqlException {
 public:
  QueryException(
      int num_executed_queries,
      OperationResult failure_type,
      unsigned int mysql_errno,
      const std::string& mysql_error,
      std::shared_ptr<const ConnectionKey> conn_key,
      Duration elapsed_time)
      : MysqlException(
            failure_type,
            mysql_errno,
            mysql_error,
            std::move(conn_key),
            elapsed_time),
        num_executed_queries_(num_executed_queries) {}

  // In case of MultiQuery was ran, some queries might have succeeded
  int numExecutedQueries() const {
    return num_executed_queries_;
  }

 private:
  int num_executed_queries_;
};

class Connection;

class DbResult : public OperationResultBase {
 public:
  DbResult(
      std::unique_ptr<Connection>&& conn,
      OperationResult result,
      std::shared_ptr<const ConnectionKey> conn_key,
      Duration elapsed_time);
  virtual ~DbResult() override;

  // Default move constructors
  // Note that these are actually "default", but are specified in the .cpp file.
  // If we try to mark them as "default" here, we need to know the size of
  // Connection, but including Connection.h here causes circular dependency
  // issues.  We need to resolve them at some point, but for now we do it this
  // way.
  DbResult(DbResult&& other) noexcept;
  DbResult& operator=(DbResult&& other) noexcept;

  // Disable copy constructor
  DbResult(const DbResult&) = delete;
  DbResult& operator=(const DbResult&) = delete;

  bool ok() const;

  // releases the connection that was used for the async operation.
  // Call this only in the future interface.
  std::unique_ptr<Connection> releaseConnection();

  OperationResult operationResult() const {
    return result_;
  }

 private:
  std::unique_ptr<Connection> conn_;

  OperationResult result_;
};

class ConnectResult : public DbResult {
 public:
  ConnectResult(
      std::unique_ptr<Connection>&& conn,
      OperationResult result,
      std::shared_ptr<const ConnectionKey> conn_key,
      Duration elapsed_time,
      uint32_t num_attempts);

  uint32_t numAttempts() const {
    return num_attempts_;
  }

 private:
  uint32_t num_attempts_;
};

template <typename SingleMultiResult>
class FetchResult : public DbResult {
 public:
  FetchResult(
      SingleMultiResult query_result,
      int num_queries_executed,
      uint64_t result_size,
      std::unique_ptr<Connection>&& conn,
      OperationResult result,
      std::shared_ptr<const ConnectionKey> conn_key,
      Duration elapsed)
      : DbResult(std::move(conn), result, std::move(conn_key), elapsed),
        fetch_result_(std::move(query_result)),
        num_queries_executed_(num_queries_executed),
        result_size_(result_size) {}

  int numQueriesExecuted() const {
    return num_queries_executed_;
  }

  uint64_t resultSize() const {
    return result_size_;
  }

  const SingleMultiResult& queryResult() const {
    return fetch_result_;
  }

  SingleMultiResult&& stealQueryResult() {
    return std::move(fetch_result_);
  }

 private:
  SingleMultiResult fetch_result_;

  int num_queries_executed_;
  uint64_t result_size_;
};

// A QueryResult encapsulates the data regarding a query, as rows fetched,
// last insert id, etc.
// It is intended to create a layer over a collection of RowBlock of the same
// query.
// It is not not given index access for sake of efficiency that in this
// collection.
//
// Iterator access is provided to loop between Row's. We give the rows
// sequentially in the same order they where added in RowBlocks.
//
// for (const auto& row : query_result) {
//  ...
// }
class QueryResult {
 public:
  using RespAttrs = AttributeMap;
  class Iterator;

  explicit QueryResult(int queryNum);

  ~QueryResult() = default;

  // Copy Constructor
  QueryResult(const QueryResult& other) = delete;
  QueryResult& operator=(const QueryResult& other) = delete;
  // Move Constructor
  QueryResult(QueryResult&& other) noexcept;

  // Move assignment
  QueryResult& operator=(QueryResult&& other) noexcept;

  int queryNum() const {
    return query_num_;
  }

  bool hasRows() const {
    return num_rows_ > 0;
  }

  // Partial is set true when this has part of the results, as in a callback.
  // When the QueryResult has all the data for a query this is false, typically
  // when the query is completely ran before user starts capturing results.
  bool partial() const {
    return partial_;
  }

  // A QueryResult is ok when it is a partial result during the operation
  // given in callbacks or the query has succeeded.
  bool ok() const;

  // TODO#4890524: Remove this call
  bool succeeded() const;

  RowFields* getRowFields() const {
    return row_fields_info_.get();
  }
  std::shared_ptr<RowFields> getSharedRowFields() const {
    return row_fields_info_;
  }

  // Only call this if you are in a callback and really want the Rows.
  // If you want to iterate through rows just use the iterator class here.
  RowBlock& currentRowBlock() {
    CHECK_THROW(
        partial() && row_blocks_.size() == 1, db::OperationStateException);
    return row_blocks_[0];
  }

  // Only call this if you are in a callback and really want just the ownership
  // over the Rows. Another way to obtain the ownership is moving the
  // QueryResult to a location of your preference and the Rows are going to be
  // moved to the new location.
  // If you want to iterate through rows just use the iterator class here.
  RowBlock stealCurrentRowBlock() {
    CHECK_THROW(
        partial() && row_blocks_.size() == 1, db::OperationStateException);
    RowBlock ret(std::move(row_blocks_[0]));
    row_blocks_.clear();
    return ret;
  }

  // Only call this if the fetch operation has ended. There are two ways to own
  // the RowBlocks, you can either use this method or move QueryResult to a
  // location of your preference and the RowBlocks are going to be moved to
  // the new location as well. If you want to iterate through rows just use the
  // iterator class here.
  std::vector<RowBlock>&& stealRows() {
    return std::move(row_blocks_);
  }

  // Only call this if the fetch operation has ended.
  // If you want to iterate through rows just use the iterator class here.
  const std::vector<RowBlock>& rows() const {
    return row_blocks_;
  }

  void setRowBlocks(std::vector<RowBlock>&& row_blocks) {
    num_rows_ = 0;
    row_blocks_ = std::move(row_blocks);
    for (const auto& block : row_blocks_) {
      num_rows_ += block.numRows();
    }
  }

  void setOperationResult(OperationResult op_result);

  // Last insert id (aka mysql_insert_id).
  uint64_t lastInsertId() const {
    return last_insert_id_;
  }

  void setLastInsertId(uint64_t last_insert_id) {
    last_insert_id_ = last_insert_id;
  }

  // Number of rows affected (aka mysql_affected_rows).
  uint64_t numRowsAffected() const {
    return num_rows_affected_;
  }

  void setNumRowsAffected(uint64_t num_rows_affected) {
    num_rows_affected_ = num_rows_affected;
  }

  const std::optional<std::string>& mysqlInfo() const {
    return mysql_info_;
  }

  void setMysqlInfo(const std::optional<std::string>& mysql_info) {
    mysql_info_ = mysql_info;
  }

  const std::optional<uint64_t>& rowsMatched() const {
    return rows_matched_;
  }
  void setRowsMatched(const std::optional<uint64_t> rows_matched) {
    rows_matched_ = rows_matched;
  }

  // Current GTID
  const std::string& recvGtid() const {
    return recv_gtid_;
  }

  void setRecvGtid(const std::string& recv_gtid) {
    recv_gtid_ = recv_gtid;
  }

  // Query did not use an index
  bool noIndexUsed() const {
    return no_index_used_;
  }

  void setNoIndexUsed(bool no_index_used) {
    no_index_used_ = no_index_used;
  }

  // Query was slow
  bool wasSlow() const {
    return was_slow_;
  }

  void setWasSlow(bool was_slow) {
    was_slow_ = was_slow;
  }

  // Current response attributes
  const RespAttrs& responseAttributes() const {
    return resp_attrs_;
  }

  void setResponseAttributes(RespAttrs resp_attrs) {
    resp_attrs_ = std::move(resp_attrs);
  }

  // Not included in responseAttributes().
  const DeferredAttributesFn& deferredResponseAttributes() const {
    return deferred_resp_attrs_;
  }

  void setDeferredResponseAttributes(DeferredAttributesFn resp_attrs) {
    deferred_resp_attrs_ = std::move(resp_attrs);
  }

  unsigned int warningsCount() const {
    return warnings_count_;
  }

  void setWarningsCount(unsigned int warnings_count) {
    warnings_count_ = warnings_count;
  }

  // This can be called for complete or partial results. It's going to return
  // the total of rows stored in the QueryResult.
  size_t numRows() const {
    return num_rows_;
  }

  size_t numBlocks() const {
    return row_blocks_.size();
  }

  // Function for easier lookup of single row result, in case the result has
  // more rows, it will throw exception
  Row getOnlyRow() const {
    assertOnlyRow();
    return row_blocks_.at(0).getRow(0);
  }

  class Iterator : public boost::iterator_facade<
                       Iterator,
                       const Row,
                       boost::single_pass_traversal_tag,
                       const Row> {
   public:
    Iterator() = default;

    Iterator(
        const std::vector<RowBlock>* row_block_vector,
        size_t block_number,
        size_t row_number_in_block)
        : row_block_vector_(row_block_vector),
          current_block_number_(block_number),
          current_row_in_block_(row_number_in_block) {}

    void increment() {
      ++current_row_in_block_;
      if (current_row_in_block_ >=
          row_block_vector_->at(current_block_number_).numRows()) {
        ++current_block_number_;
        current_row_in_block_ = 0;
      }
    }
    Iterator operator+(int n) {
      Iterator it = *this;
      for (auto ii = 0; ii < n; ++ii) {
        ++it;
      }

      return it;
    }
    const Row dereference() const {
      return row_block_vector_->at(current_block_number_)
          .getRow(current_row_in_block_);
    }
    bool equal(const Iterator& other) const {
      return (
          row_block_vector_ == other.row_block_vector_ &&
          current_block_number_ == other.current_block_number_ &&
          current_row_in_block_ == other.current_row_in_block_);
    }

   private:
    const std::vector<RowBlock>* row_block_vector_{nullptr};
    size_t current_block_number_{0};
    size_t current_row_in_block_{0};
  };

  Iterator begin() const {
    return Iterator(&row_blocks_, 0, 0);
  }

  Iterator end() const {
    return Iterator(&row_blocks_, row_blocks_.size(), 0);
  }

  void setRowFields(std::shared_ptr<RowFields> row_fields_info) {
    row_fields_info_ = std::move(row_fields_info);
  }

  void appendRowBlock(RowBlock&& block) {
    num_rows_ += block.numRows();
    row_blocks_.emplace_back(std::move(block));
  }

  void setPartialRows(RowBlock&& partial_row_blocks_) {
    row_blocks_.clear();
    num_rows_ = partial_row_blocks_.numRows();
    row_blocks_.emplace_back(std::move(partial_row_blocks_));
  }

  void setPartial(bool partial) {
    partial_ = partial;
  }

 private:
  void assertOnlyRow() const {
    CHECK_THROW(numRows() == 1, std::out_of_range);
  }
  std::shared_ptr<RowFields> row_fields_info_;
  int query_num_;
  bool partial_;
  bool no_index_used_ = false;
  bool was_slow_ = false;

  uint64_t num_rows_;
  uint64_t num_rows_affected_;
  uint64_t last_insert_id_;
  std::string recv_gtid_;
  RespAttrs resp_attrs_;
  DeferredAttributesFn deferred_resp_attrs_;
  unsigned int warnings_count_;
  std::optional<std::string> mysql_info_;
  std::optional<uint64_t> rows_matched_;

  OperationResult operation_result_;

  std::vector<RowBlock> row_blocks_;
};

using DbMultiQueryResult = FetchResult<std::vector<QueryResult>>;
using DbQueryResult = FetchResult<QueryResult>;

} // namespace facebook::common::mysql_client
