#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Installs a package on a clean system and starts OwlSql (specs/releases.md §4, decision 271):
#
#   packaging/linux/smoke-test.sh <image> <package file>
#
# Runs in a container of <image> (ubuntu:22.04, debian:12, fedora:41, …): installs the .deb or
# .rpm with the system's package manager, which must find every dependency, or runs the AppImage;
# checks with --list-plugins that the three database drivers load and no feature plugin fails;
# starts it under Xvfb with a throwaway data directory and checks that it created owlsql.db.
# Needs Docker.
set -euo pipefail

image=$1
package=$(realpath "$2")
name=$(basename "$package")

docker run --rm -v "$package:/pkg/$name:ro" "$image" bash -euo pipefail -c '
    name=$1
    if command -v apt-get >/dev/null; then
        export DEBIAN_FRONTEND=noninteractive
        apt-get update -qq
        case "$name" in
            *.deb) apt-get install -y -qq --no-install-recommends "/pkg/$name" xvfb xauth >/dev/null ;;
            *) apt-get install -y -qq --no-install-recommends xvfb xauth libgl1 libegl1 \
                   libfontconfig1 libxkbcommon-x11-0 libxcb-cursor0 libxcb-icccm4 libxcb-image0 \
                   libxcb-keysyms1 libxcb-randr0 libxcb-render-util0 libxcb-shape0 libxcb-xinerama0 \
                   libxcb-xkb1 libdbus-1-3 libsecret-1-0 libglib2.0-0 >/dev/null ;;
        esac
    else
        case "$name" in
            *.rpm) dnf install -y -q "/pkg/$name" xorg-x11-server-Xvfb xorg-x11-xauth >/dev/null ;;
            *) dnf install -y -q xorg-x11-server-Xvfb xorg-x11-xauth mesa-libGL mesa-libEGL \
                   fontconfig libxkbcommon-x11 xcb-util-cursor xcb-util-wm xcb-util-image \
                   xcb-util-keysyms xcb-util-renderutil libsecret glib2 dbus-libs >/dev/null ;;
        esac
    fi
    case "$name" in
        *.AppImage) cp "/pkg/$name" /tmp/owlsql; chmod +x /tmp/owlsql; exe=/tmp/owlsql
                    export APPIMAGE_EXTRACT_AND_RUN=1 ;;
        *) exe=$(command -v owlsql) ;;
    esac
    echo "== $name on $(. /etc/os-release; echo "$PRETTY_NAME"): $exe"
    xvfb-run -a "$exe" --version
    xvfb-run -a "$exe" --data-dir /tmp/owl-list --list-plugins | tee /tmp/plugins.txt \
        || { echo "A plugin did not load"; exit 1; }
    grep -qx "Drivers: mysql, postgres, sqlite" /tmp/plugins.txt \
        || { echo "The drivers did not load"; exit 1; }
    xvfb-run -a timeout 15 "$exe" --data-dir /tmp/owl --new-instance > /tmp/owl.log 2>&1 || true
    cat /tmp/owl.log
    test -f /tmp/owl/data/owlsql.db || { echo "No owlsql.db"; exit 1; }
    if [ -e /usr/share/applications/org.owlsql.OwlSql.desktop ]; then
        test -f /usr/share/icons/hicolor/256x256/apps/org.owlsql.OwlSql.png
        test -f /usr/share/metainfo/org.owlsql.OwlSql.metainfo.xml
    fi
    echo "== OK"
' smoke "$name"
