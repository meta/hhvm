<?hh

function curlRequest($url, $opts = '') {
  $output = null;
  $return_var = -1;
  exec(
    "curl --silent $opts --connect-timeout 2 --max-time 5 ".
    escapeshellarg($url),
    inout $output,
    inout $return_var,
  );
  return tuple($return_var, implode("\n", $output ?? vec[]));
}

function runHttpsOnlyTest() {
  $pid = posix_getpid();
  $serverProc = null;
  $dir = sys_get_temp_dir().'/hhvm_https_only'.$pid;
  try {
    if (!is_dir($dir)) mkdir($dir);
    $output = null;
    $return_var = -1;
    exec(
      'openssl req -x509 -newkey rsa:2048 -nodes -days 1 '.
      '-subj /CN=localhost '.
      '-addext subjectAltName=DNS:localhost,IP:127.0.0.1 '.
      '-keyout '.escapeshellarg($dir.'/key.pem').
      ' -out '.escapeshellarg($dir.'/cert.pem').' 2>/dev/null',
      inout $output,
      inout $return_var,
    );
    if ($return_var !== 0) {
      echo "openssl failed\n";
      return;
    }
    file_put_contents(
      $dir.'/both.pem',
      file_get_contents($dir.'/cert.pem').file_get_contents($dir.'/key.pem'),
    );

    // startServer() polls the plaintext port, so start the server directly.
    $adminPort = null;
    $httpsPort = null;
    for ($attempt = 0; $attempt < 5 && $serverProc === null; $attempt++) {
      $serverPort = get_random_port(null, null);
      $adminPort = get_random_port($serverPort, null);
      $httpsPort = get_random_port($serverPort, $adminPort);
      $customArgs = ' -vServer.EnablePlainText=false'.
        ' -vServer.EnableSSL=true'.
        ' -vServer.SSLPort='.$httpsPort.
        ' -vServer.SSLCertificateFile='.$dir.'/both.pem'.
        ' -vServer.SSLCertificateKeyFile='.$dir.'/both.pem';
      $cmd = getServerCmd(
        $serverPort,
        $adminPort,
        false,
        __DIR__.'/..',
        __DIR__.'/../server_root',
        $customArgs,
      );
      tlog('Starting server with command: '.$cmd);
      $pipes = dict[];
      $proc = proc_open($cmd, dict[], inout $pipes);
      if (!is_resource($proc)) continue;
      for ($i = 0; $i < 20; $i++) {
        $status = proc_get_status($proc);
        if ($status === false || !$status['running']) break;
        list($code, $body) = curlRequest(
          'https://127.0.0.1:'.$httpsPort.'/hello.php',
          '--insecure',
        );
        if ($code === 0 && strpos($body, 'Hello, World!') === 0) {
          $serverProc = $proc;
          break;
        }
        sleep(1);
      }
      if ($serverProc === null) {
        killChildren($pid);
        proc_close($proc);
      }
    }
    if ($serverProc === null) {
      dumpLogFilesToStdoutAndDie();
    }

    list($httpsCode, $httpsBody) = curlRequest(
      'https://127.0.0.1:'.$httpsPort.'/hello.php',
      '--insecure',
    );
    echo 'https: '.$httpsCode.' '.
      (strpos($httpsBody, 'Hello, World!') === 0 ? 'ok' : $httpsBody)."\n";

    // curl exits 7 when it cannot connect.
    list($httpCode, $_) = curlRequest(
      'http://127.0.0.1:'.$serverPort.'/hello.php',
    );
    echo 'http connect failed: '.($httpCode === 7 ? 'yes' : 'no ('.$httpCode.')')."\n";

    // The admin server still listens, and stopping through it drains the
    // one remaining listener.
    stopServer($adminPort, $serverProc);
    $serverProc = null;
    echo "stopped cleanly\n";
  } catch (Exception $e) {
    error_log("Caught exception, test failed, pid=$pid, exn=\n".(string)$e);
    killChildren($pid);
    if ($serverProc) proc_close($serverProc);
    error_log('test failed');
    exit(-1);
  }
}

<<__EntryPoint>>
function main() {
  require __DIR__ . '/../../util/server_tests.inc';
  ServerUtilServerTests::$LOG_ROOT = ServerUtilServerTests::working_dir() . '/hhvm_server';
  runHttpsOnlyTest();
}
