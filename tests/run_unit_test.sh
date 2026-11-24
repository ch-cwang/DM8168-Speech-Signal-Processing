#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=${TMPDIR:-/tmp}/dm8168_spsc_fir_test

gcc -std=c99 -O2 -Wall -Wextra \
    -I"$ROOT/shared" -I"$ROOT/dsp" \
    "$ROOT/tests/test_spsc_fir.c" \
    -o "$OUT"
"$OUT"
