<?hh

final class CDataSoapClient extends SoapClient {
  public string $content = '';
  public string $type = 'string';

  <<__Override>>
  public function __dorequest(
    string $request,
    string $location,
    string $action,
    int $version,
    bool $oneway = false,
  ): mixed {
    return '<env:Envelope'.
      ' xmlns:env="http://schemas.xmlsoap.org/soap/envelope/"'.
      ' xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance"'.
      ' xmlns:xsd="http://www.w3.org/2001/XMLSchema">'.
      '<env:Body><testResponse><return xsi:type="xsd:'.$this->type.'">'.
      $this->content.
      '</return></testResponse></env:Body></env:Envelope>';
  }
}

function cdata_client(string $content): CDataSoapClient {
  $client = new CDataSoapClient(null, dict[
    'uri' => 'urn:soap-cdata',
    'location' => 'unused://soap-cdata',
    'soap_version' => SOAP_1_1,
  ]);
  $client->content = $content;
  return $client;
}
