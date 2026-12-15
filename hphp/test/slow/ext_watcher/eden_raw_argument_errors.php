<?hh

function show_argument_error(string $label, mixed $reply): void {
  invariant(
    $reply is dict<_, _> &&
      count($reply) === 1 &&
      array_key_exists('error', $reply),
    '%s: expected only an error, got %s',
    $label,
    var_export($reply, true),
  );
  $error = $reply['error'];
  invariant(
    $error is dict<_, _> &&
      ($error['category'] ?? null) === 'argument' &&
      ($error['message'] ?? null) is string &&
      $error['message'] !== '',
    '%s: expected a structured argument error, got %s',
    $label,
    var_export($error, true),
  );
  echo $label.": argument\n";
}

<<__EntryPoint>>
async function main(): Awaitable<void> {
  invariant(HH\watcher_eden_enabled(), 'The EdenFS watcher must be enabled');
  $position = shape(
    'mountGeneration' => 1,
    'sequenceNumber' => 1,
    'snapshotHash' => str_repeat("\x00", 20),
  );
  $commit = $position['snapshotHash'];

  // Every raw API must reject relative mount roots before connecting.
  show_argument_error(
    'journal relative mount',
    await HH\watcher_eden_get_journal_position('relative-mount'),
  );
  show_argument_error(
    'changes relative mount',
    await HH\watcher_eden_changes_since_v2('relative-mount', $position),
  );
  show_argument_error(
    'revisions relative mount',
    await HH\watcher_eden_get_scm_status_between_revisions(
      'relative-mount',
      $commit,
      $commit,
    ),
  );
  show_argument_error(
    'working copy relative mount',
    await HH\watcher_eden_get_working_copy_scm_status('relative-mount', $commit),
  );

  // The unused socket makes connecting instead of validating a test failure.
  show_argument_error(
    'changes malformed position',
    await HH\watcher_eden_changes_since_v2('/unused', shape()),
  );
  show_argument_error(
    'changes malformed options',
    await HH\watcher_eden_changes_since_v2(
      '/unused',
      $position,
      shape('includedRoots' => 'src'),
    ),
  );
  show_argument_error(
    'changes non-integer sequence',
    await HH\watcher_eden_changes_since_v2(
      '/unused',
      shape(
        'mountGeneration' => 1,
        'sequenceNumber' => 1.5,
        'snapshotHash' => $commit,
      ),
    ),
  );
}
