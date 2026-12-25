#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
OUT_DIR="$ROOT_DIR/build"
mkdir -p "$OUT_DIR"

if command -v zig >/dev/null 2>&1; then
    echo "Cross-compiling Shutup.exe via zig c++ (x86_64-windows-gnu)..."
    RES_OBJ=""
    if [[ -f "$ROOT_DIR/../assets/logo.ico" ]]; then
        (cd "$ROOT_DIR/src" && zig rc shutup.rc "$OUT_DIR/shutup.res")
        RES_OBJ="$OUT_DIR/shutup.res"
    fi
    zig c++ \
        -target x86_64-windows-gnu \
        -std=c++17 \
        -Os \
        -s \
        -Wall -Wextra \
        -municode \
        -Wl,--subsystem,windows \
        "$ROOT_DIR/src/main.cpp" \
        ${RES_OBJ:+"$RES_OBJ"} \
        -o "$OUT_DIR/Shutup.exe" \
        -lole32 -lshell32 -luser32 -lgdi32 -ladvapi32 -luuid
elif command -v x86_64-w64-mingw32-g++ >/dev/null 2>&1; then
    echo "Compiling Shutup.exe via mingw-w64..."
    x86_64-w64-mingw32-g++ \
        -std=c++17 \
        -Os \
        -s \
        -Wall -Wextra \
        -mwindows \
        -municode \
        -static-libgcc -static-libstdc++ \
        "$ROOT_DIR/src/main.cpp" \
        -o "$OUT_DIR/Shutup.exe" \
        -lole32 -lshell32 -luser32 -lgdi32 -ladvapi32 -luuid
else
    echo "Error: zig or mingw-w64 required to cross-compile Windows binary." >&2
    exit 1
fi

ls -lh "$OUT_DIR/Shutup.exe"
