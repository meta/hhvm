<?hh

// If you update this file, make sure `ext_watcher.php` is synced as well.

namespace HH {

  type WatcherOptions = shape(
    ?'repo_root' => string,
    ?'include_paths' => vec<string>,
    ?'include_extensions' => vec<string>,
    ?'exclude_paths' => vec<string>,
    ?'exclude_extensions' => vec<string>,
    ?'relative_root' => string,
    ?'fields' => keyset<string>,
    ?'socket_path' => string,
    ?'sync_timeout' => int,
    ?'defer_vcs' => bool,
    ?'empty_on_fresh_instance' => bool,
  );

  // More detailed description of the fields are here: https://www.internalfb.com/intern/staticdocs/watchman/docs/cmd/query#available-fields.
  type WatcherFileResult = shape(
    ?'content.sha1hex' => string,
    ?'exists' => bool,
    ?'cclock' => string,
    ?'oclock' => string,
    ?'ctime' => int,
    ?'ctime_ms' => int,
    ?'ctime_us' => int,
    ?'ctime_ns' => int,
    ?'ctime_f' => float,
    ?'mtime' => int,
    ?'mtime_ms' => int,
    ?'mtime_us' => int,
    ?'mtime_ns' => int,
    ?'mtime_f' => float,
    ?'size' => int,
    ?'mode' => int,
    ?'uid' => int,
    ?'gid' => int,
    ?'ino' => int,
    ?'dev' => int,
    ?'nlink' => int,
    ?'new' => bool,
    ?'type' => string,
    ?'symlink_target' => string,
  );

  type WatcherResult = shape(
    'clock' => string,
    'files' => dict<string, WatcherFileResult>,
    'is_fresh_instance' => bool
  );

  function watcher_query(
    WatcherOptions $options,
    ?string $clock = null
  ): Awaitable<string>;

  function watcher_get_clock(
    ?WatcherOptions $options = null,
  ): Awaitable<string>;

  type EdenWatcherChange = shape(
    'kind' => string,
    ?'path' => string,
    ?'from' => string,
    ?'to' => string,
    ?'file_type' => int,
    ?'name' => string,
    ?'reason' => int,
  );

  type EdenWatcherResult = shape(
    'clock' => string,
    'changes' => vec<EdenWatcherChange>,
  );

  function watcher_eden_enabled(): bool;

  function watcher_eden_get_clock(string $mount_root): Awaitable<string>;

  // Query the entire mount. Use a new baseline after a lost_changes event.
  function watcher_eden_changes_since(
    string $mount_root,
    string $clock,
  ): Awaitable<EdenWatcherResult>;

  // Raw Thrift journal position; snapshotHash is binary, not hex.
  type EdenWatcherJournalPosition = shape(
    'mountGeneration' => int,
    'sequenceNumber' => int,
    'snapshotHash' => string,
  );

  type EdenWatcherChangesSinceV2Options = shape(
    ?'root' => string,
    ?'includedRoots' => vec<string>,
    ?'excludedRoots' => vec<string>,
    ?'includedSuffixes' => vec<string>,
    ?'excludedSuffixes' => vec<string>,
  );

  type EdenWatcherFileChange = shape(
    'fileType' => int,
    'path' => string,
  );

  type EdenWatcherRenameChange = shape(
    'fileType' => int,
    'from' => string,
    'to' => string,
  );

  // Known unions have one arm; unknown or empty unions are empty shapes.
  type EdenWatcherSmallChange = shape(
    ?'added' => EdenWatcherFileChange,
    ?'modified' => EdenWatcherFileChange,
    ?'removed' => EdenWatcherFileChange,
    ?'renamed' => EdenWatcherRenameChange,
    ?'replaced' => EdenWatcherRenameChange,
  );

  type EdenWatcherLargeChange = shape(
    // Commit hashes are binary, not hex.
    ?'commitTransition' => shape('from' => string, 'to' => string),
    ?'directoryRenamed' => shape('from' => string, 'to' => string),
    ?'lostChanges' => shape('reason' => int),
  );

  type EdenWatcherStateChange = shape(
    ?'stateEntered' => shape('name' => string),
    ?'stateLeft' => shape('name' => string),
  );

  // Raw nested Thrift unions, with mount-relative binary file paths.
  type EdenWatcherRawChange = shape(
    ?'smallChange' => EdenWatcherSmallChange,
    ?'largeChange' => EdenWatcherLargeChange,
    ?'stateChange' => EdenWatcherStateChange,
  );

  type EdenWatcherResultV2 = shape(
    'toPosition' => EdenWatcherJournalPosition,
    'changes' => vec<EdenWatcherRawChange>,
  );

  type EdenWatcherScmStatus = shape(
    'entries' => dict<string, int>,
    'errors' => dict<string, string>,
    // Use these ordered paths to reconstruct PHP dict insertion order.
    'entryPaths' => vec<string>,
    'errorPaths' => vec<string>,
  );

  type EdenWatcherError = shape(
    // eden, transport, protocol, application, argument, cancelled, or internal.
    'category' => string,
    'message' => string,
    ?'errorType' => int,
    ?'errorCode' => int,
  );

  // Exactly one of result or error is present.
  type EdenWatcherReply<T> = shape(
    ?'result' => T,
    ?'error' => EdenWatcherError,
  );

  function watcher_eden_get_journal_position(
    string $mount_root,
  ): Awaitable<EdenWatcherReply<EdenWatcherJournalPosition>>;

  function watcher_eden_changes_since_v2(
    string $mount_root,
    EdenWatcherJournalPosition $from_position,
    EdenWatcherChangesSinceV2Options $options = shape(),
  ): Awaitable<EdenWatcherReply<EdenWatcherResultV2>>;

  // Commit arguments may be 20-byte binary or 40-character hex hashes.
  function watcher_eden_get_scm_status_between_revisions(
    string $mount_root,
    string $old_commit,
    string $new_commit,
  ): Awaitable<EdenWatcherReply<EdenWatcherScmStatus>>;

  function watcher_eden_get_working_copy_scm_status(
    string $mount_root,
    string $parent_commit,
  ): Awaitable<EdenWatcherReply<EdenWatcherScmStatus>>;

  function ext_watcher_version(): int;

} // namespace HH
