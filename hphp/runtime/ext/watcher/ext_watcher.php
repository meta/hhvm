<?hh

// If you update this, make sure to update the corresponding `ext_watcher.hhi` file.

namespace HH {

type WatcherOptions = shape(
  ?'repo_root' => string,
  ?'include_paths' => vec<string>,
  ?'include_extensions' => vec<string>,
  ?'exclude_paths' => vec<string>,
  ?'exclude_extensions' => vec<string>,
  ?'relative_root' => string,

  // The fields of the file result set that the query should include.
  // Allowed values:  sha1hex
  ?'fields' => keyset<string>,

  // Watchman specific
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

// This will return a JSON-encoded string of the result.
<<__Native>>
function watcher_query(
  /* WatcherOptions */ mixed $options,
  /* ?string */ mixed $clock = null
): Awaitable<string>;

<<__Native>>
function watcher_get_clock(
  /* WatcherOptions */ ?mixed $options = null,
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

<<__Native>>
function watcher_eden_enabled(): bool;

// The clock is opaque and must only be reused with the same checkout.
<<__Native>>
function watcher_eden_get_clock(string $mount_root): Awaitable<string>;

// Query the entire mount, including VCS and asserted-state events. File paths
// are mount-relative binary strings; commit IDs are hex. A lost_changes event
// requires rebuilding the baseline before using the returned clock.
<<__Native>>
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

// Paths are relative to the requested root, or the mount when root is absent.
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

<<__Native>>
function watcher_eden_get_journal_position(
  string $mount_root,
): Awaitable<EdenWatcherReply<EdenWatcherJournalPosition>>;

<<__Native>>
function watcher_eden_changes_since_v2(
  string $mount_root,
  /* EdenWatcherJournalPosition */ mixed $from_position,
  /* EdenWatcherChangesSinceV2Options */ mixed $options = shape(),
): Awaitable<EdenWatcherReply<EdenWatcherResultV2>>;

// Commit arguments may be 20-byte binary or 40-character hex hashes.
<<__Native>>
function watcher_eden_get_scm_status_between_revisions(
  string $mount_root,
  string $old_commit,
  string $new_commit,
): Awaitable<EdenWatcherReply<EdenWatcherScmStatus>>;

<<__Native>>
function watcher_eden_get_working_copy_scm_status(
  string $mount_root,
  string $parent_commit,
): Awaitable<EdenWatcherReply<EdenWatcherScmStatus>>;

/**
 * This should be bumped with every non-backwards compatible API change.
 * 1 => first version
 */
function ext_watcher_version(): int {
  return (int)\phpversion("watch");
}

} // namespace HH
