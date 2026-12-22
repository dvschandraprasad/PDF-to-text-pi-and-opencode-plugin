#!/bin/sh
# Build pdftext (text pipeline + MuPDF page rendering) with native GCC.
# MuPDF is not shipped in this repository. Run scripts/fetch_mupdf.sh first.
set -e
cd "$(dirname "$0")"
mkdir -p bin build
MU=vendor/mupdf-src
if [ ! -f "$MU/build/release/libmupdf.a" ] || [ ! -f "$MU/build/release/libmupdf-third.a" ]; then
    echo "error: MuPDF static libs not found under $MU/build/release/." >&2
    echo "Run:  sh scripts/fetch_mupdf.sh" >&2
    exit 1
fi
gcc -O3 -march=native -std=c11 -msse4.1 -Isrc -Ivendor/zlib -I"$MU/include" \
    -o bin/pdftext \
    src/main.c src/pdf.c src/render.c src/pipeline.c src/tests.c \
    vendor/zlib/adler32.c vendor/zlib/crc32.c vendor/zlib/inflate.c \
    vendor/zlib/inffast.c vendor/zlib/inftrees.c vendor/zlib/zutil.c \
    "$MU/build/release/libmupdf.a" "$MU/build/release/libmupdf-third.a" -lm
echo "built bin/pdftext ($(wc -c < bin/pdftext) bytes)"
