#!/bin/sh
# Native USB + UDP receivers (dps2usb.c, dps2udp.c + rice_dec.c, FPGA Rice v1+v2 rk_dec.c from patch/fpga/scope9/blk, zlib): host/dpos2/_dps2usb.so (ctypes, usbnative.py)
set -e
cd "$(dirname "$0")"
gcc -O3 -march=native -fPIC -shared -Wall -Wextra -Werror -pthread dps2usb.c dps2udp.c rice_dec.c ../../patch/fpga/scope9/blk/rk_dec.c -lz -o _dps2usb.so
python3 -c "import so_check; so_check.write_stamp()"
echo "built $(pwd)/_dps2usb.so"
