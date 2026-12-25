#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
BIN_DIR="${HOME}/.local/bin"
APP_DIR="${HOME}/.local/share/applications"

mkdir -p "$BIN_DIR" "$APP_DIR"
install -m 755 "$DIR/shutup" "$BIN_DIR/shutup"
sed "s|^Exec=.*|Exec=${BIN_DIR}/shutup|" "$DIR/shutup.desktop" > "$APP_DIR/shutup.desktop"

echo "Installed shutup -> $BIN_DIR/shutup"
echo "Desktop entry    -> $APP_DIR/shutup.desktop"
echo "Run 'shutup &' to start, or bind 'shutup --toggle' to Ctrl+Shift+M on Wayland."
