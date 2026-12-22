#!/bin/sh
# Download MuPDF 1.26.3 (AGPL-3.0) and build the two static libs pdftext links.
# Layout created:  vendor/mupdf-src/            MuPDF source
#                  vendor/mupdf-src/build/release/libmupdf.a
#                  vendor/mupdf-src/build/release/libmupdf-third.a
# Needs: curl, tar, make, gcc, ar, ranlib.
set -e
cd "$(dirname "$0")/.."
VER=1.26.3
URL="https://mupdf.com/downloads/archive/mupdf-${VER}-source.tar.gz"
SHA256="ab467fc2d888cd8424cdce4bc6dd7ec61f34820582ddf3769a336e6909d9a48e"
TAR="vendor/mupdf-${VER}-source.tar.gz"
MU=vendor/mupdf-src

mkdir -p vendor
if [ ! -d "$MU/source" ]; then
    if [ ! -f "$TAR" ]; then
        echo "downloading $URL"
        curl -fL --retry 3 -o "$TAR" "$URL"
    fi
    got=$(sha256sum "$TAR" | awk '{print $1}')
    if [ "$got" != "$SHA256" ]; then
        echo "error: sha256 mismatch for $TAR" >&2
        echo "  expected $SHA256" >&2
        echo "  got      $got" >&2
        echo "If MuPDF repacked the archive, update SHA256 in this script." >&2
        exit 1
    fi
    echo "sha256 ok ($SHA256)"
    rm -rf "$MU"
    mkdir -p "$MU"
    tar xzf "$TAR" --strip-components=1 -C "$MU"
fi

cd "$MU"
make -j"$(nproc)" build=release libs \
    CC=gcc AR=ar RANLIB=ranlib \
    XCFLAGS="-Wno-error -msse4.1"
ls -l build/release/libmupdf.a build/release/libmupdf-third.a
echo "MuPDF ${VER} libs ready. Now run: sh build.sh"
