<?hh

function takes_null(null $_): void {}

function nested_loop_second_iteration(): void {
  foreach (vec[1] as $_) {
    $previous = null;
    foreach (vec[1] as $_) {
      takes_null($previous);
      $previous = true;
    }
  }
}
