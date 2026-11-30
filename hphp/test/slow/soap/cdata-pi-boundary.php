<?hh

<<__EntryPoint>>
function main_cdata_pi_boundary(): void {
  require_once __DIR__.'/cdata-client.inc';
  $client = cdata_client('<![CDATA[a]]><?cut boundary?><![CDATA[b]]>');
  $client->__soapcall('test', vec[]);
  echo "accepted\n";
}
