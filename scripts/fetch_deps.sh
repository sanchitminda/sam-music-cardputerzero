#!/usr/bin/env bash
# Fetch vendored single-header dependencies (miniaudio, stb_image).
set -euo pipefail

MINIAUDIO_VERSION="${MINIAUDIO_VERSION:-0.11.21}"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$HERE/third_party"
mkdir -p "$DEST"

fetch() {  # fetch <url> <out>
  local url="$1" out="$2"
  if [ -f "$out" ] && [ "${FORCE:-0}" != "1" ]; then
    echo "$(basename "$out") already present (set FORCE=1 to re-download)."
    return 0
  fi
  echo "Downloading $(basename "$out")"
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL "$url" -o "$out"
  elif command -v wget >/dev/null 2>&1; then
    wget -qO "$out" "$url"
  else
    echo "Need curl or wget to download dependencies." >&2
    exit 1
  fi
}

fetch "https://raw.githubusercontent.com/mackron/miniaudio/${MINIAUDIO_VERSION}/miniaudio.h" "$DEST/miniaudio.h"
fetch "https://raw.githubusercontent.com/nothings/stb/master/stb_image.h" "$DEST/stb_image.h"
echo "Deps ready."
