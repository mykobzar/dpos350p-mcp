#!/bin/sh
# Port E rules test (L1-B). sh run.sh <target adapter targets/*.c> [gcc flags…] → exit 0 = no violations.
# Built in a temporary folder; the adapter itself pulls in the target sources via -I/include (their files are not changed).
set -e
D=$(cd "$(dirname "$0")" && pwd)
A=$1; shift
T=$(mktemp -d "${TMPDIR:-/tmp}/porte.XXXXXX")
trap 'rm -rf "$T"' EXIT
gcc -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -Wno-sign-compare -I"$D" "$@" "$D/pemodel.c" "$A" -o "$T/t"
"$T/t"
