#!/bin/sh
# build.sh [OUT.bin] : the whole image from these sources: make_image.py (the patches and all code in flash), then the RAM blocks (hot.c, t16.c / .S, t16l.S)
# that buildhot.py links for this image and embedhot.py puts into it. Reads ../stock-v1.10.bin, writes OUT, touches no device.
set -e
cd "$(dirname "$0")"
OUT=${1:-../quill-f75-custom.bin}
python3 make_image.py --out "$OUT"
python3 buildhot.py . "$OUT"
python3 embedhot.py . "$OUT"
