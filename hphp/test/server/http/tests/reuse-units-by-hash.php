<?hh

<<__EntryPoint>>
function main() :mixed{
  require __DIR__.'/test_multifile.inc';
  runDefaultSandboxTest(
    3,
    '-vEval.ReuseUnitsByHash=1',
    '',
    'main.php',
    'basic-multifile.php',
  );
}
