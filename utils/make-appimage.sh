#!/bin/bash
# Assemble an AppDir for MII and turn it into an AppImage.
#
# Usage: make-appimage.sh <mii_emu_gl.mapp> <appdir> <output.appimage> [arch]

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BIN="${1:?missing executable}"
APPDIR="${2:?missing AppDir}"
OUT="${3:?missing output AppImage}"
ARCH="${4:-$(uname -m)}"

# Libraries that should come from the host system. This follows the AppImage
# excludelist: glibc/libstdc++/libgcc, the OpenGL driver stack, X11/xcb, and
# ALSA (which needs to talk to the host's sound configuration).
excluded=(
	'ld-linux*'
	'libc.so.*'
	'libm.so.*'
	'libmvec.so.*'
	'libdl.so.*'
	'libpthread.so.*'
	'librt.so.*'
	'libutil.so.*'
	'libresolv.so.*'
	'libanl.so.*'
	'libnss_*.so.*'
	'libthread_db.so.*'
	'libBrokenLocale.so.*'
	'libgcc_s.so.*'
	'libstdc++.so.*'
	'libGL.so.*'
	'libEGL.so.*'
	'libGLX.so.*'
	'libGLdispatch.so.*'
	'libOpenGL.so.*'
	'libdrm.so.*'
	'libgbm.so.*'
	'libglapi.so.*'
	'libX11.so.*'
	'libX11-xcb.so.*'
	'libxcb*.so.*'
	'libasound.so.*'
	'libwayland-client.so.*'
)

is_excluded() {
	local name="$1" pattern
	for pattern in "${excluded[@]}"; do
		case "$name" in
			$pattern) return 0 ;;
		esac
	done
	return 1
}

rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/bin" "$APPDIR/usr/lib"

cp "$BIN" "$APPDIR/usr/bin/mii_emu_gl"
chmod +x "$APPDIR/usr/bin/mii_emu_gl"
cp "$ROOT/contrib/AppRun" "$APPDIR/AppRun"
chmod +x "$APPDIR/AppRun"
cp "$ROOT/contrib/mii_emu.desktop" "$APPDIR/mii_emu.desktop"
cp "$ROOT/contrib/mii-icon-64.png" "$APPDIR/mii-icon-64.png"

while read -r name path; do
	[ -n "$name" ] || continue
	if is_excluded "$name"; then
		continue
	fi
	cp -L "$path" "$APPDIR/usr/lib/$name"
	chmod 644 "$APPDIR/usr/lib/$name"
done < <(ldd "$BIN" | awk '$2 == "=>" && $3 ~ /^\// { print $1, $3 }')

rm -f "$OUT"
ARCH="$ARCH" appimagetool --no-appstream "$APPDIR" "$OUT"
