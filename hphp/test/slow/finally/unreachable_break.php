<?hh

function probe(): int {
  try {
    echo 'B';
    return 10;
  } finally {
    do {
      try {
        echo 'C';
        if (false) break;
        echo 'N';
      } finally {
        echo 'I';
      }
      echo 'T';
    } while (false);
    echo 'A';
  }
  echo 'Z';
  return 30;
}

<<__EntryPoint>>
function main() {
  $n = probe();
  echo "$n\n";
}
