<?hh

const string UNIT_REUSE_MAIN = <<<'EOD'
<?hh

function load(string $name): void {
  HH\classname_to_class($name);
}

<<__EntryPoint>>
function main(): void {
  require_once __DIR__."/strict/Target.php";
  $first = file_exists(__DIR__."/strict.toml");
  echo $first ? "loose: " : "strict: ";
  try {
    load("Target");
    echo "allowed\n";
  } catch (InvalidOperationException $_) {
    echo "blocked\n";
  }
  // A new inode marks the change even within one timestamp tick.
  if ($first) rename(__DIR__."/strict.toml", __DIR__."/PACKAGES.toml");
}
EOD;

// Two requests in one process. Between them, only PACKAGES.toml changes, so
// Target recompiles to the same bytecode but is now strict.
<<__EntryPoint>>
function unit_reuse_main(): void {
  foreach (vec[0, 1] as $by_hash) {
    $root = tempnam(sys_get_temp_dir(), "unit-reuse");
    unlink($root);
    mkdir($root."/strict", 0777, true);
    file_put_contents($root."/.hhvmconfig.hdf", "");
    file_put_contents($root."/PACKAGES.toml", "[packages]\n");
    file_put_contents(
      $root."/strict.toml",
      "[packages.strict]\n".
      "include_paths = [\"//strict/\"]\n".
      "enable_strict_isolation = true\n",
    );
    file_put_contents($root."/strict/Target.php", "<?hh\nclass Target {}\n");
    file_put_contents($root."/main.php", UNIT_REUSE_MAIN);

    echo "ReuseUnitsByHash=".$by_hash."\n";
    echo shell_exec(
      HH\__internal\hhvm_binary().
      " --no-config -vEval.PackagesTomlFileName=PACKAGES.toml".
      " -vEval.ReuseUnitsByHash=".$by_hash.
      " --count=2 ".escapeshellarg($root."/main.php")." 2>&1",
    );
  }
}
