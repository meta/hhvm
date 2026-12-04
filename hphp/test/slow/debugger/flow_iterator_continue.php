<?hh

class A extends RecursiveDirectoryIterator {
  public function current() {
    return 'current() called';
  }
}

<<__EntryPoint>> function main(): void {
  $dir = tempnam(sys_get_temp_dir(), 'flow_iterator_continue');
  invariant($dir !== false, 'Could not allocate the iterator fixture');
  invariant(unlink($dir) && mkdir($dir), 'Could not create the iterator fixture');

  try {
    invariant(touch($dir.'/a') && touch($dir.'/b'), 'Could not create fixture files');
    $it = new RecursiveIteratorIterator(
      new A($dir, FilesystemIterator::SKIP_DOTS),
      RecursiveIteratorIterator::SELF_FIRST,
    );

    foreach ($it as $a) {
      var_dump($a);
    }
  } finally {
    unlink($dir.'/a');
    unlink($dir.'/b');
    rmdir($dir);
  }
}
