<?hh

<<__EntryPoint>>
function main_cdata_text_boundary(): void {
  require_once __DIR__.'/cdata-client.inc';
  $client = cdata_client(
    '<![CDATA[a]]><![CDATA[b]]>text<![CDATA[c]]><![CDATA[d]]>',
  );
  $client->__soapcall('test', vec[]);
  echo "accepted\n";
}
