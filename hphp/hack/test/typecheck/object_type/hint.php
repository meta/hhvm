//// disabled.php
<?hh
function disabled(?object $x): void {}
function assertion(mixed $x): void {
  $x as object;
}

//// enabled.php
<?hh
<<file:__EnableUnstableFeatures('object_type')>>
function enabled(?object $x): void {}

//// qualified.php
<?hh
function relative(HH\object $x): void {}
function absolute(\HH\object $x): void {}
