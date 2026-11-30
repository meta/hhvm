<?hh

<<__EntryPoint>>
function main_adjacent_cdata(): void {
  require_once __DIR__.'/cdata-client.inc';
  $client = cdata_client('');
  $cases = dict[
    'adjacent' => tuple('string', '<![CDATA[a]]><![CDATA[b]]>', 'ab'),
    'empty' => tuple('string', '<![CDATA[]]><![CDATA[]]>', ''),
    'empty boundaries' => tuple(
      'string',
      '<![CDATA[]]><![CDATA[a]]><![CDATA[]]><![CDATA[b]]><![CDATA[]]>',
      'ab',
    ),
    'split terminator' => tuple(
      'string',
      '<![CDATA[a]]]]><![CDATA[>b]]>',
      'a]]>b',
    ),
    'whitespace' => tuple('string', "<![CDATA[ \t]]><![CDATA[\n ]]>", " \t\n "),
    'token retains cdata' => tuple(
      'token',
      "<![CDATA[ a\t]]><![CDATA[\nb ]]>",
      " a\t\nb ",
    ),
    'base64' => tuple('base64Binary', '<![CDATA[YQ]]><![CDATA[Bi]]>', "a\0b"),
    'ignored comment' => tuple(
      'string',
      '<![CDATA[a]]><!-- ignored --><![CDATA[b]]>',
      'ab',
    ),
  ];
  foreach ($cases as $name => list($type, $content, $expected)) {
    $client->type = $type;
    $client->content = $content;
    echo $name.': ';
    $actual = $client->__soapcall('test', vec[]);
    var_dump($actual === $expected);
    if ($actual !== $expected) {
      var_dump($actual);
    }
  }

  $client->type = 'anyType';
  $client->content =
    '<first xsi:type="xsd:string"><![CDATA[a]]><![CDATA[b]]></first>'.
    '<nested xsi:type="xsd:anyType">'.
    '<value xsi:type="xsd:string"><![CDATA[c]]><![CDATA[d]]></value>'.
    '</nested>'.
    '<last xsi:type="xsd:string"><![CDATA[e]]><![CDATA[f]]></last>';
  $result = $client->__soapcall('test', vec[]);
  $actual = vec[$result->first, $result->nested->value, $result->last];
  echo 'nested siblings: ';
  var_dump($actual === vec['ab', 'cd', 'ef']);
  if ($actual !== vec['ab', 'cd', 'ef']) {
    var_dump($actual);
  }
}
