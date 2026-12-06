#!/bin/sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT_DIR=${TMPDIR:-/tmp}
FirOut="$OUT_DIR/dm8168_spsc_fir_test"
SpatialOut="$OUT_DIR/dm8168_dynamic_spatial_test"

gcc -std=c99 -O2 -Wall -Wextra \
    -I"$ROOT/shared" -I"$ROOT/dsp" \
    "$ROOT/tests/test_spsc_fir.c" \
    -o "$FirOut"
"$FirOut"

gcc -std=c99 -O2 -Wall -Wextra -Werror \
    -I"$ROOT/shared" -I"$ROOT/dsp" \
    "$ROOT/tests/test_dynamic_spatial.c" \
    -o "$SpatialOut"
"$SpatialOut"
