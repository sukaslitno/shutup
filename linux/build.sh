#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
OUT_DIR="$ROOT_DIR/build"
mkdir -p "$OUT_DIR"

CFLAGS="$(pkg-config --cflags gio-2.0 libpulse libpulse-mainloop-glib)"
LIBS="$(pkg-config --libs gio-2.0 libpulse libpulse-mainloop-glib) -ldl"

echo "Compiling shutup (Linux native C, -Os)..."
cc -std=c11 -Os -s -Wall -Wextra \
    "$ROOT_DIR/src/main.c" \
    $CFLAGS $LIBS \
    -o "$OUT_DIR/shutup"

ls -lh "$OUT_DIR/shutup"
