#!/bin/sh
# Host-side tests for firmware logic shared by tag and gateway (no ESP-IDF needed).
set -e
cd "$(dirname "$0")"
ROOT=../..
OUT=${TMPDIR:-/tmp}/rtls_host_test
cc -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined \
   -I shim -I $ROOT/tag-firmware/main -I $ROOT/gateway-firmware/main \
   test_payload.c $ROOT/tag-firmware/main/payload.c \
   $ROOT/gateway-firmware/main/adv_parse.c $ROOT/gateway-firmware/main/agg.c \
   $ROOT/gateway-firmware/main/json_min.c -o "$OUT" 2>/dev/null || \
cc -std=c11 -Wall -Wextra -Werror -O1 -g \
   -I shim -I $ROOT/tag-firmware/main -I $ROOT/gateway-firmware/main \
   test_payload.c $ROOT/tag-firmware/main/payload.c \
   $ROOT/gateway-firmware/main/adv_parse.c $ROOT/gateway-firmware/main/agg.c \
   $ROOT/gateway-firmware/main/json_min.c -o "$OUT"
"$OUT" | tee "$OUT.log"
VEC=$(grep '^VECTOR' "$OUT.log" | cut -d' ' -f2)
PYTHONPATH=$ROOT/server/backend python3 check_vector.py "$VEC"
