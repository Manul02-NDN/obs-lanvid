#!/bin/sh
set -eu

BIN="$1"
BUNDLE_DIR="$2"

for fw in QtCore QtGui QtWidgets; do
  OLD=$(otool -L "$BIN" | awk -v fw="$fw" '$1 ~ fw ".framework" {print $1; exit}')
  if [ -n "$OLD" ] && [ "$OLD" != "@rpath/${fw}.framework/Versions/A/${fw}" ]; then
    install_name_tool -change "$OLD" "@rpath/${fw}.framework/Versions/A/${fw}" "$BIN" || true
  fi
done

codesign --force --deep --sign - "$BUNDLE_DIR" || true
