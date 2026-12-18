#!/usr/bin/env bash
# Build the project on-device (or any Debian ARM64 host).
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
cd "$HERE"

bash "$HERE/scripts/fetch_deps.sh"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "$(nproc)"

echo
echo "Built:"
echo "  build/cardputer-music   (UI)"
echo "  build/cardputer-musicd  (audio daemon)"
echo
echo "Run:  ./build/cardputer-music"
