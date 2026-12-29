#!/bin/sh
# Host-side test of the C code shared by the Arduino tag and gateway sketches
# (payload builder, advertising parser, batch aggregator, JSON command parser).
# Usage: sh tests/run_host_tests.sh [path/to/ble-rtls/server/backend]
#   The optional argument enables the C <-> Python HMAC vector check against the server.
set -e
cd "$(dirname "$0")"
OUT=${TMPDIR:-/tmp}/rtls_arduino_host_test
cc -std=c11 -Wall -Wextra -Werror -O1 -g \
   -I shim -I ../rtls_tag -I ../rtls_gateway \
   test_payload.c ../rtls_tag/payload.c \
   ../rtls_gateway/adv_parse.c ../rtls_gateway/agg.c ../rtls_gateway/json_min.c -o "$OUT"
"$OUT" | tee "$OUT.log"
if [ -n "$1" ]; then
    VEC=$(grep '^VECTOR' "$OUT.log" | cut -d' ' -f2)
    PYTHONPATH="$1" python3 check_vector.py "$VEC"
fi
