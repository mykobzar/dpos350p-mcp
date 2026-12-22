#!/bin/sh
# Build the C Rice decoder for host/dpos2 (ctypes, rice_c.py): host/dpos2/_rice_dec.so
set -e
cd "$(dirname "$0")"
gcc -O3 -march=native -fPIC -shared -Wall -Wextra -Werror rice_dec.c ../../patch/fpga/scope9/blk/rk_dec.c -o _rice_dec.so
echo "built $(pwd)/_rice_dec.so"
