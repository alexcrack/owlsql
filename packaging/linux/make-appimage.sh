#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The AppImage (specs/releases.md §4, decision 271), from a configured and built tree:
#
#   packaging/linux/make-appimage.sh <build dir> <output dir>
#
# Installs the build into an AppDir (the same tree as the .deb's /opt/owlsql, Qt included), adds
# the AppRun, desktop file and icon at its root, and packs it with appimagetool and the AppImage
# runtime, both pinned by version and SHA-256 below. The file is named like the other packages:
# OwlSql-<version>-<build>-x86_64.AppImage (cmake/OwlVersion.cmake's OWL_PACKAGE_FILE_VERSION).
set -euo pipefail

build=$(realpath "$1")
out=$(realpath -m "$2")
work="${build}/appimage"
tools="${build}/_appimage_tools"

appimagetool_url=https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage
appimagetool_sha=ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
runtime_url=https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-x86_64
runtime_sha=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d

fetch() { # <url> <sha256> <file>
    if [[ ! -f "$3" ]] || ! echo "$2  $3" | sha256sum --check --status; then
        curl -fsSL --retry 3 -o "$3" "$1"
        echo "$2  $3" | sha256sum --check --strict
    fi
}

mkdir -p "$tools" "$out"
fetch "$appimagetool_url" "$appimagetool_sha" "$tools/appimagetool"
fetch "$runtime_url" "$runtime_sha" "$tools/runtime"
chmod +x "$tools/appimagetool"

# OWL_PACKAGE_FILE_VERSION and the others, written by cmake/OwlVersion.cmake.
# shellcheck disable=SC1091
source "$build/owl-version.env"

rm -rf "$work"
appdir="$work/OwlSql.AppDir"
cmake --install "$build" --strip --prefix "$appdir/usr"
# Starts usr/bin/owlsql with its own path as argv[0].
cat > "$appdir/AppRun" <<'APPRUN'
#!/bin/sh
here=$(dirname "$(readlink -f "$0")")
exec "$here/usr/bin/owlsql" "$@"
APPRUN
chmod +x "$appdir/AppRun"
cp "$appdir/usr/share/applications/org.owlsql.OwlSql.desktop" "$appdir/"
cp "$appdir/usr/share/icons/hicolor/256x256/apps/org.owlsql.OwlSql.png" "$appdir/"
ln -s org.owlsql.OwlSql.png "$appdir/.DirIcon"

file="$out/OwlSql-${OWL_PACKAGE_FILE_VERSION}-x86_64.AppImage"
# APPIMAGE_EXTRACT_AND_RUN: appimagetool is itself an AppImage, and CI containers have no FUSE.
ARCH=x86_64 APPIMAGE_EXTRACT_AND_RUN=1 "$tools/appimagetool" --no-appstream \
    --runtime-file "$tools/runtime" "$appdir" "$file"
echo "$file"
