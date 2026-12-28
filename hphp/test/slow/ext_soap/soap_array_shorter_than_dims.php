<?hh

// A SOAP-encoded array whose rows are shorter than its declared dimensions
// must be encoded only from the elements it has, with empty items for the
// missing positions. Before the fix the encoder read past the end of the
// short row.

class CapturingSoapClient extends SoapClient {
  public function __dorequest(
    $request,
    $location,
    $action,
    $version,
    $one_way = 0,
  ): mixed {
    $dom = new DOMDocument('1.0');
    $dom->loadXML($request);
    $body = $dom->getElementsByTagNameNS(
      'http://schemas.xmlsoap.org/soap/envelope/',
      'Body',
    )->item(0);
    $param = $body->firstChild->firstChild;
    $type = $param->getAttributeNS(
      'http://schemas.xmlsoap.org/soap/encoding/',
      'arrayType',
    );
    $items = vec[];
    foreach ($param->childNodes as $item) {
      $items[] = $item->nodeName.'='.$item->textContent;
    }
    echo $action.' '.$type.' ['.implode(', ', $items)."]\n";
    return '';
  }
}

function send(SoapClient $client, string $fn, mixed $arg): void {
  try {
    $client->__soapcall($fn, vec[$arg]);
  } catch (SoapFault $e) {
    // The empty response is not valid SOAP; only the request matters here.
  }
}

<<__EntryPoint>>
function main(): void {
  $client = new CapturingSoapClient(
    __DIR__.'/soap_array_shorter_than_dims.wsdl',
    dict['cache_wsdl' => WSDL_CACHE_NONE, 'soap_version' => SOAP_1_1],
  );

  // Even rows.
  send($client, 'sendMatrix', vec[vec[1, 2, 3], vec[4, 5, 6]]);
  // Second row shorter than the first: the rest must be empty items.
  send($client, 'sendMatrix', vec[vec[1, 2, 3], vec[4]]);
  send($client, 'sendMatrix', vec[vec[1, 2, 3], vec[]]);
  // The same, padded by hand: must encode exactly like the line above it.
  send($client, 'sendMatrix', vec[vec[1, 2, 3], vec[4, null, null]]);
  // Second row longer than the first: extra elements are not sent.
  send($client, 'sendMatrix', vec[vec[1], vec[2, 3, 4]]);
  // Empty outer array: every declared size is 0.
  send($client, 'sendMatrix', vec[]);

  // One dimension, declared size 4 but only two elements. The items match
  // the hand-padded call below it; only the inferred item type differs.
  send($client, 'sendVec4', vec[1, 2]);
  send($client, 'sendVec4', vec[1, 2, null, null]);
  send($client, 'sendVec4', vec[1, 2, 3, 4]);
}
