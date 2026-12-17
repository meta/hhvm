<?hh
<<__EntryPoint>> function main(): void {
$rc = new ReflectionClass(XSLTProcessor::class);
echo $rc->getMethod('setSecurityPrefs')->invoke(new XMLReader(), 0xdeadbeef);
}
