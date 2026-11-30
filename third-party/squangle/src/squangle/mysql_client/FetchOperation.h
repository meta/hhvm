/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 * All rights reserved.
 *
 * This source code is licensed under the BSD-style license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include "squangle/mysql_client/Operation.h"
#include "squangle/mysql_client/Query.h"
#include "squangle/mysql_client/Row.h"

namespace facebook::common::mysql_client {

class MysqlHandler;

// This class encapsulates the operations and access to the MySQL ResultSet.
// When the consumer receives a notification for RowsFetched, it should
// consume `rowStream`:
//   while (rowStream->hasNext()) {
//     EphemeralRow row = consumeRow();
//   }
// The state within RowStream is also used for FetchOperation to know
// whether or not to go to next query.
class RowStream {
 public:
  RowStream(
      std::unique_ptr<InternalResult> mysql_query_result,
      std::unique_ptr<InternalRowMetadata> metadata);

  EphemeralRow consumeRow();

  bool hasNext();

  EphemeralRowFields* getEphemeralRowFields() noexcept {
    if (!row_fields_) {
      return nullptr;
    }
    return &*row_fields_;
  }

  std::shared_ptr<EphemeralRowFields> getEphemeralRowFieldsShared() {
    return row_fields_;
  }

  const folly::Optional<EphemeralRow>& getCurrentRow() noexcept {
    return current_row_;
  }

  uint64_t numRowsSeen() const noexcept {
    return num_rows_seen_;
  }

  uint64_t queryResultSize() const noexcept {
    return query_result_size_;
  }

  void close() {
    if (mysql_query_result_) {
      mysql_query_result_->close();
    }
  }

  size_t numRows() const {
    return mysql_query_result_ ? mysql_query_result_->numRows() : 0;
  }

  folly::coro::Task<void> co_crank() {
    // If needed, crank the query result
    co_await mysql_query_result_->co_crank();
  }

  ~RowStream() = default;

  // non-copyable
  RowStream(const RowStream&) = delete;
  RowStream& operator=(const RowStream&) = delete;

  // movable
  RowStream(RowStream&&) = default;
  RowStream& operator=(RowStream&&) = default;

 private:
  friend class FetchOperationImpl;
  bool slurp();
  // user shouldn't take information from this
  bool hasQueryFinished() {
    return query_finished_;
  }

  bool query_finished_ = false;
  uint64_t num_rows_seen_ = 0;
  uint64_t query_result_size_ = 0;

  // All memory lifetime is guaranteed by FetchOperation.
  std::unique_ptr<InternalResult> mysql_query_result_;
  folly::Optional<EphemeralRow> current_row_;
  std::shared_ptr<EphemeralRowFields> row_fields_;
};

class FetchOperationImpl : virtual public OperationBase {
 public:
  using RespAttrs = AttributeMap;

  explicit FetchOperationImpl(
      db::OperationType operation_type,
      LoggingFuncsPtr logging_funcs)
      : logging_funcs_(std::move(logging_funcs)),
        operation_type_(operation_type) {}
  virtual ~FetchOperationImpl() override = default;

  // Returns the operation type (Query, MultiQuery, MultiQueryStream)
  db::OperationType getOperationType() const override {
    return operation_type_;
  }

  std::shared_ptr<folly::fbstring> getRenderedQuery() const noexcept {
    return rendered_query_;
  }

  int numQueriesExecuted() const {
    CHECK_THROW(
        state() != OperationState::Pending, db::OperationStateException);
    return num_queries_executed_;
  }

  uint64_t resultSize() const {
    CHECK_THROW(
        state() != OperationState::Unstarted, db::OperationStateException);
    return total_result_size_;
  }

  bool noIndexUsed() const noexcept {
    return no_index_used_;
  }

  bool wasSlow() const noexcept {
    return was_slow_;
  }

  int numCurrentQuery() const noexcept {
    return num_current_query_;
  }

  void setUseChecksum(bool useChecksum) noexcept {
    use_checksum_ = useChecksum;
  }

  void setMiscTags(std::vector<std::string> miscTags) {
    CHECK_THROW(
        state() == OperationState::Unstarted, db::OperationStateException);
    misc_tags_ = std::move(miscTags);
  }

  const std::vector<std::string>& getMiscTags() const noexcept {
    return misc_tags_;
  }

  void cancel() override;

  uint64_t currentLastInsertId() const;
  uint64_t currentAffectedRows() const;
  const std::string& currentRecvGtid() const;
  const std::optional<std::string>& currentMysqlInfo() const;
  const std::optional<uint64_t> currentRowsMatched() const;

  // Parses the "Rows matched: X" value from MySQL info string.
  // Returns std::nullopt if the info string is empty or doesn't contain the
  // pattern.
  static std::optional<uint64_t> parseRowsMatchedFromMysqlInfo(
      const std::optional<std::string>& mysqlInfo);
  const RespAttrs& currentRespAttrs() const;
  DeferredAttributesFn currentDeferredRespAttrs() const;
  unsigned int currentWarningsCount() const;

  RowStream* rowStream();

  virtual bool hasDataInNativeFormat() const = 0;

  virtual void pauseForConsumer() = 0;
  virtual void resume() = 0;
  virtual bool isPaused() const = 0;

 protected:
  enum class FetchAction {
    StartQuery,
    InitFetch,
    Fetch,
    WaitForConsumer,
    CompleteQuery,
    CompleteOperation
  };

  FetchAction getActiveFetchAction() const {
    return active_fetch_action_.load(std::memory_order_relaxed);
  }

  void setActiveFetchAction(FetchAction action) {
    active_fetch_action_.store(action, std::memory_order_relaxed);
  }

  FetchAction exchangeActiveFetchAction(FetchAction action) {
    return active_fetch_action_.exchange(action);
  }

  void setFetchAction(FetchAction action);
  static folly::StringPiece toString(FetchAction action);

  FetchOperation& getOp() const;

  // Read the response attributes
  RespAttrs readResponseAttributes();

  virtual bool isStreamAccessAllowed() const = 0;

  [[nodiscard]] const MultiQuery& queries() const;
  [[nodiscard]] bool slurp() {
    return current_row_stream_->slurp();
  }
  [[nodiscard]] bool hasQueryFinished() {
    return current_row_stream_->hasQueryFinished();
  }

  // Functions to deal with the connection
  [[nodiscard]] const InternalConnection& getInternalConnection() const;

  [[nodiscard]] std::string generateTimeoutError(
      std::string rowData,
      Millis elapsed) const;

  /// Renders the query using the prefix callback (if any) and stores the
  /// result in rendered_query_. Call this at the start of specializedRun().
  /// @return true on success, false if query parsing failed (error is set on
  ///         the operation before returning)
  [[nodiscard]] bool renderQuery();

  /// Whether checksums are enabled for this operation. Protocols that do not
  /// yet support checksums override this to return false.
  virtual bool usingChecksums() const;

  /// Sets up query attributes and checksum on the connection.
  /// Call this after renderQuery() in specializedRun().
  /// @param internalConn The InternalConnection to set attributes on
  /// @return 0 on success, non-zero error code on failure (error is set on
  ///         the operation before returning)
  [[nodiscard]] int setupQueryAttributes(InternalConnection& internalConn);

  /// Logs query completion and notifies callbacks. Call this from
  /// specializedCompleteOperation() in derived classes.
  /// @param result The operation result (Succeeded, Failed, TimedOut, etc.)
  /// @param maxThreadBlockTime Maximum time any thread was blocked (MySQL only)
  /// @param totalThreadBlockTime Total thread block time across all blocks
  /// (MySQL only)
  void logQueryCompletion(
      OperationResult result,
      Duration maxThreadBlockTime = Duration(),
      Duration totalThreadBlockTime = Duration());

  std::shared_ptr<folly::fbstring> rendered_query_;

  // Current query data
  folly::Optional<RowStream> current_row_stream_;
  bool query_executed_ = false;
  bool no_index_used_ = false;
  bool use_checksum_ = false;
  bool was_slow_ = false;
  // TODO: Rename `executed` to `succeeded`
  int num_queries_executed_ = 0;
  // During a `notify` call, the consumer might want to know the index of the
  // current query, that's what `num_current_query_` is counting.
  int num_current_query_ = 0;
  // Best effort attempt to calculate the size of the result set in bytes.
  // Only counts the actual data in rows, not bytes sent over the wire, and
  // doesn't include column/table metadata or mysql packet overhead
  uint64_t total_result_size_ = 0;

  uint64_t rows_received_ = 0;

  uint64_t current_affected_rows_ = 0;
  uint64_t current_last_insert_id_ = 0;
  unsigned int current_warnings_count_ = 0;
  std::string current_recv_gtid_;
  std::optional<std::string> current_mysql_info_;
  std::optional<uint64_t> current_rows_matched_;
  RespAttrs current_resp_attrs_;

  // Per-statement stats, appended once per successfully completed statement.
  // For a single-statement query these will have length 1; for a multi-query
  // of N statements where the Kth fails, they will have length K-1 (the loop
  // bails out of CompleteQuery before appending on failure). The vectors run
  // parallel — entry i describes the i-th statement.
  std::vector<uint64_t> per_query_rows_received_;
  std::vector<uint64_t> per_query_rows_affected_;
  std::vector<uint64_t> per_query_last_insert_id_;
  std::vector<std::optional<uint64_t>> per_query_rows_matched_;

  // Caller-defined labels emitted only to mysql_client_logs.misc_tags.
  std::vector<std::string> misc_tags_;

  // Snapshot the current_* values plus the current row stream's rowcount
  // into the per-query vectors. Call from CompleteQuery's success branch.
  void appendCurrentQueryStats() {
    per_query_rows_received_.push_back(
        current_row_stream_ ? current_row_stream_->numRows() : 0);
    per_query_rows_affected_.push_back(current_affected_rows_);
    per_query_last_insert_id_.push_back(current_last_insert_id_);
    per_query_rows_matched_.push_back(current_rows_matched_);
  }

  // When the Fetch gets paused, active fetch action moves to `WaitForConsumer`
  // and the action that got paused gets saved so that `resume` can set it
  // properly afterwards.
  FetchAction paused_action_ = FetchAction::StartQuery;

  LoggingFuncsPtr logging_funcs_;
  db::OperationType operation_type_;

 private:
  std::atomic<FetchAction> active_fetch_action_ = FetchAction::StartQuery;
};

// A fetching operation (query or multiple queries) use the same primary
// actions. This is an abstract base for this kind of operation.
// FetchOperation controls the flow of fetching a result:
//  - When there are rows to be read, it will identify it and call the
//  subclasses
// for them to consume the state;
//  - When there are no rows to be read or an error happened, proper
//  notifications
// will be made as well.
// This is the only Operation that can be paused, and the pause should only be
// called from within `notify` calls. That will allow another thread to read
// the state.
class FetchOperation : public Operation {
 public:
  using RespAttrs = AttributeMap;

  // Number of queries that succeed to execute
  int numQueriesExecuted() const {
    return impl_->numQueriesExecuted();
  }

  uint64_t resultSize() const {
    return impl_->resultSize();
  }

  FetchOperation& setUseChecksum(bool useChecksum) noexcept {
    impl_->setUseChecksum(useChecksum);
    return *this;
  }

  FetchOperation& setMiscTags(std::vector<std::string> miscTags) {
    impl_->setMiscTags(std::move(miscTags));
    return *this;
  }

  // Streaming calls. Should only be called when using the StreamCallback.
  // TODO#10716355: We shouldn't let these functions visible for non-stream
  // mode. Leaking for tests.
  uint64_t currentLastInsertId() const {
    return impl_->currentLastInsertId();
  }
  uint64_t currentAffectedRows() const {
    return impl_->currentAffectedRows();
  }
  const std::string& currentRecvGtid() const {
    return impl_->currentRecvGtid();
  }
  const std::optional<std::string>& currentMysqlInfo() const {
    return impl_->currentMysqlInfo();
  }
  const std::optional<uint64_t> currentRowsMatched() const {
    return impl_->currentRowsMatched();
  }
  const RespAttrs& currentRespAttrs() const {
    return impl_->currentRespAttrs();
  }
  DeferredAttributesFn currentDeferredRespAttrs() const {
    return impl_->currentDeferredRespAttrs();
  }
  unsigned int currentWarningsCount() const {
    return impl_->currentWarningsCount();
  }

  bool noIndexUsed() const noexcept {
    return impl_->noIndexUsed();
  }

  bool wasSlow() const noexcept {
    return impl_->wasSlow();
  }

  int numCurrentQuery() const {
    return impl_->numCurrentQuery();
  }

  RowStream* rowStream() {
    return impl_->rowStream();
  }

  // Stalls the FetchOperation until `resume` is called.
  // This is used to allow another thread to access the functions.
  void pauseForConsumer() {
    impl_->pauseForConsumer();
  }

  // Resumes the operation to the action it was before `pause` was called.
  // Should only be called after pause.
  void resume() {
    if (impl_) {
      impl_->resume();
    }
  }

  bool isPaused() const {
    return impl_->isPaused();
  }

  bool hasDataInNativeFormat() const {
    return impl_->hasDataInNativeFormat();
  }

  // Overridden in child classes and invoked when the Query fetching
  // has done specific actions that might be needed for report (callbacks,
  // store fetched data, initialize data).
  virtual void notifyInitQuery() = 0;
  virtual void notifyRowsReady() = 0;
  virtual bool notifyQuerySuccess(bool more_results) = 0;
  virtual void notifyFailure(OperationResult result) = 0;
  virtual void notifyOperationCompleted(OperationResult result) = 0;

 protected:
  friend FetchOperationImpl;

  MultiQuery queries_;

  const MultiQuery& queries() const noexcept {
    return queries_;
  }

  FetchOperation(
      std::unique_ptr<FetchOperationImpl> impl,
      std::vector<Query>&& queries);
  FetchOperation(
      std::unique_ptr<FetchOperationImpl> impl,
      MultiQuery&& multi_query);

 private:
  OperationBase* impl() override {
    return (OperationBase*)impl_.get();
  }
  const OperationBase* impl() const override {
    return (OperationBase*)impl_.get();
  }

  std::unique_ptr<FetchOperationImpl> impl_;
};

} // namespace facebook::common::mysql_client
