#!/usr/bin/env bash
# Launch the native zero-Python C++ cog-zero conversational chat shell.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="$SCRIPT_DIR/standalone/build-release"
BIN="$BUILD_DIR/cog0"

if [ ! -x "$BIN" ]; then
  echo "[cog0-chat] Building Release (-O3) cog0 binary..."
  cmake -S "$SCRIPT_DIR/standalone" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF >/dev/null
  cmake --build "$BUILD_DIR" --target cog0 -j"$(nproc)"
fi

exec "$BIN" --chat "$@"
