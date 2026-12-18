#!/usr/bin/env bash
# Build a .deb for CardputerZero (ARM64). Run this ON the device (or an arm64
# Debian host). Submission-path-compliant: every packaged file lives in a
# Debian-standard location with a package-name prefix. The launcher entry and
# icon are installed by the maintainer scripts (postinst/postrm) at install
# time, which is the CardputerZero convention ("a maintainer script is required").
set -euo pipefail

HERE="$(cd "$(dirname "$0")/.." && pwd)"
cd "$HERE"

VERSION="${1:-0.1.0}"
REVISION="${REVISION:-1}"
ARCH="$(dpkg --print-architecture)"
PKG="cardputer-music"
STAGE="build/pkgroot"

bash "$HERE/scripts/fetch_deps.sh"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "$(nproc)"

rm -rf "$STAGE"
cmake --install build --prefix "$STAGE/usr"   # /usr/bin/${PKG}, /usr/bin/${PKG}d, /usr/share/${PKG}/icon.png

mkdir -p "$STAGE/DEBIAN"
cat > "$STAGE/DEBIAN/control" <<EOF
Package: ${PKG}
Version: ${VERSION}-${REVISION}
Architecture: ${ARCH}
Maintainer: Sanchit Minda <sanchitminda@gmail.com>
Section: sound
Priority: optional
Depends: libc6, libstdc++6, libfreetype6, libavformat60 | libavformat61, libavcodec60 | libavcodec61, libavutil58 | libavutil59, libswresample4 | libswresample5
Description: SaM Music player for CardputerZero
 A framebuffer music player with split-screen UI, cover art, themes,
 an FFT visualizer, multi-folder library with fast cached startup,
 universal format support (FFmpeg), and headset-button + jack control.
 Playback runs in a background daemon.
EOF

# postinst: register the app with the CardputerZero launcher.
cat > "$STAGE/DEBIAN/postinst" <<EOF
#!/bin/sh
set -e
APPS=/usr/share/APPLaunch/applications
IMGS=/usr/share/APPLaunch/share/images
if [ -d /usr/share/APPLaunch ]; then
  mkdir -p "\$APPS" "\$IMGS"
  [ -f /usr/share/${PKG}/icon.png ] && cp -f /usr/share/${PKG}/icon.png "\$IMGS/${PKG}.png" || true
  cat > "\$APPS/${PKG}.desktop" <<DESK
[Desktop Entry]
Name=SaM Music player
Exec=/usr/bin/${PKG}
Terminal=false
Icon=share/images/${PKG}.png
Type=Application
DESK
fi
exit 0
EOF
chmod 0755 "$STAGE/DEBIAN/postinst"

# postrm: clean up the launcher entry on removal.
cat > "$STAGE/DEBIAN/postrm" <<EOF
#!/bin/sh
set -e
rm -f /usr/share/APPLaunch/applications/${PKG}.desktop /usr/share/APPLaunch/share/images/${PKG}.png || true
exit 0
EOF
chmod 0755 "$STAGE/DEBIAN/postrm"

OUT="${PKG}_${VERSION}-${REVISION}_${ARCH}.deb"
dpkg-deb --build --root-owner-group "$STAGE" "$OUT"
echo "Built $OUT"
echo "Packaged files:"
dpkg-deb --contents "$OUT" | awk '{print $NF}' | grep -vE '/$'
