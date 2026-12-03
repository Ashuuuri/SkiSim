#!/bin/sh
# Build and run the render preview. Usage: tools/render_preview/build.sh [out_dir]
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$HERE/../..
OUT=${1:-$HERE/out}
mkdir -p "$OUT"
cc -O2 -std=gnu11 -w -o "$HERE/preview" \
   -I"$HERE/stub" -I"$ROOT/server/src" -I"$ROOT/server/lib" -I"$ROOT/board/shared" \
   "$HERE/preview.c" "$ROOT/server/src/game.c" -lm
"$HERE/preview" "$OUT"
