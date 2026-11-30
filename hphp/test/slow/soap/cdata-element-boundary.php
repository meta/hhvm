<?hh

<<__EntryPoint>>
function main_cdata_element_boundary(): void {
  require_once __DIR__.'/cdata-client.inc';
  $client = cdata_client(
    '<![CDATA[a]]><![CDATA[b]]><child/><![CDATA[c]]><![CDATA[d]]>',
  );
  $client->__soapcall('test', vec[]);
  echo "accepted\n";
}
