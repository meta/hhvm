#!/bin/bash

# Computes the same build id as generate-buildinfo.sh (the sha1 of the input
# files' sha1s), in two steps so the large binary can be hashed as soon as it
# is linked:
#
#   generate-build-id.sh hash <out> <file>...
#     Write the sha1 of each file to <out>, one per line.
#   generate-build-id.sh combine <out> <hashes> <file>...
#     Write the build id of the files hashed into <hashes> followed by <file>...

set -eo pipefail

SHA1SUM=(openssl dgst -sha1 -r)

hash_files() {
  "${SHA1SUM[@]}" "$@" | cut -d ' ' -f 1
}

MODE=$1
OUT_FILE=$2
shift 2

case "${MODE}" in
  hash)
    hash_files "$@" > "${OUT_FILE}"
    ;;
  combine)
    HASHES=$1
    shift
    BUILD_ID=$({ cat "${HASHES}"; hash_files "$@"; } | "${SHA1SUM[@]}" | cut -b-40)
    echo -n "${BUILD_ID}" > "${OUT_FILE}"
    ;;
  *)
    echo "usage: $0 hash|combine <out> ..." >&2
    exit 1
    ;;
esac
