<?hh

// This test is currently *Linux only* due
// to the use of /proc/self/exe and
// readlink. This will not work on Windows.
// This may work on FreeBSD but has not been
// tested.
<<__EntryPoint>>
function main_core_constants() :mixed{
  $exe = readlink('/proc/self/exe');
  invariant($exe !== false && $exe !== '', 'Could not read the executable path');
  var_dump($exe === HH\__internal\hhvm_binary());
}
