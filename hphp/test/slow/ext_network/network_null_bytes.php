<?hh

// Embedded NUL bytes must be rejected rather than silently truncating the
// argument when it is passed to C APIs (GHSA-www2-q4fc-65wf, PHP bug #79405).

function check(string $label, (function(): mixed) $f): void {
  try {
    $f();
    echo "$label: no exception\n";
  } catch (InvalidArgumentException $e) {
    echo $e->getMessage(), "\n";
  }
}

<<__EntryPoint>>
function main(): void {
  check('gethostbyaddr', () ==> gethostbyaddr("127.0.0.1\0junk"));
  check('gethostbyname', () ==> gethostbyname("localhost\0.example.com"));
  check('gethostbynamel', () ==> gethostbynamel("localhost\0.example.com"));
  check('inet_pton', () ==> inet_pton("127.0.0.1\0junk"));
  check('ip2long', () ==> ip2long("127.0.0.1\0junk"));
  check('getservbyname 1', () ==> getservbyname("http\0", "tcp"));
  check('getservbyname 2', () ==> getservbyname("http", "tcp\0"));
  check('getservbyport', () ==> getservbyport(80, "tcp\0"));
  check('getprotobyname', () ==> getprotobyname("tcp\0"));
  check('checkdnsrr', () ==> checkdnsrr("localhost\0.example", "A"));
  check('dns_check_record', () ==> dns_check_record("localhost\0.example"));
  check('dns_get_record', () ==> {
    $authns = null;
    $addtl = null;
    return dns_get_record(
      "localhost\0.example", DNS_A, inout $authns, inout $addtl);
  });
  check('getmxrr', () ==> {
    $hosts = null;
    $weights = null;
    return getmxrr("localhost\0.example", inout $hosts, inout $weights);
  });
  check('dns_get_mx', () ==> {
    $hosts = null;
    $weights = null;
    return dns_get_mx("localhost\0.example", inout $hosts, inout $weights);
  });

  // NUL-free arguments are unaffected.
  var_dump(ip2long("127.0.0.1"));
  var_dump(bin2hex(inet_pton("127.0.0.1")));
}
