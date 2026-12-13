#!/bin/bash
# SN110 Open Firmware — package a release bundle
#
# Usage: ./tools/make_release.sh [version]     (default: FW_VERSION from src/common.h)
#
# Packs everything a field install needs into dist/:
#
#   dist/sn110-open-firmware-<version>.tar.gz
#   dist/SHA256SUMS
#
# The bundle holds the three ready-built device programs (build/*.bflt) and
# the install/restore tools. With it, installing needs only bash, python3,
# curl and ping on the computer: no Docker, no compiler, no git.
#
# Build the programs first:
#   make docker-bflt docker-cgi-bflt docker-flashread-bflt docker-rebootfix-bflt
#
# Copyright (c) 2026 SN110 Open Firmware Contributors
# SPDX-License-Identifier: MIT

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR/.."

FW_VERSION=$(sed -n 's/^#define FW_VERSION "\(.*\)"/\1/p' src/common.h)
VERSION="${1:-v$FW_VERSION}"
VERSION="v${VERSION#v}"
if [ "$VERSION" != "v$FW_VERSION" ]; then
    echo "❌ Version $VERSION does not match FW_VERSION \"$FW_VERSION\" in src/common.h"
    exit 1
fi

NAME="sn110-open-firmware-$VERSION"
BINARIES="build/sn110dmx.bflt build/cgi_config.bflt build/flashread.bflt build/rebootfix.bflt"
TOOLS="tools/install.sh tools/restore.sh tools/make_chk.py tools/fetch_device_base.py tools/kernel_fix.py tools/httpd_fix.py tools/live_reboot_fix.py"

for f in $BINARIES; do
    if [ ! -f "$f" ]; then
        echo "❌ $f not found. Build first:"
        echo "   make docker-bflt docker-cgi-bflt docker-flashread-bflt docker-rebootfix-bflt"
        exit 1
    fi
done

STAGE=$(mktemp -d)
trap 'rm -rf "$STAGE"' EXIT
DEST="$STAGE/$NAME"
mkdir -p "$DEST/build" "$DEST/tools/web"

cp $BINARIES "$DEST/build/"
cp $TOOLS "$DEST/tools/"
cp tools/web/* "$DEST/tools/web/"
cp README.md LICENSE "$DEST/"
# The bundled tools must run from the bundle alone: import each one there,
# away from the repository (a missing module, such as kernel_fix.py, stops here).
if ! (cd "$STAGE" && python3 -I -B -c "import sys; sys.path.insert(0, '$NAME/tools'); import make_chk, fetch_device_base, kernel_fix, httpd_fix, live_reboot_fix"); then
    echo "❌ The bundled tools do not import from the bundle (a file is missing from TOOLS)"
    exit 1
fi
echo "$VERSION" > "$DEST/VERSION"
(cd "$DEST" && { shasum -a 256 build/*.bflt 2>/dev/null || sha256sum build/*.bflt; } > SHA256SUMS)

cat > "$DEST/INSTALL.txt" <<TXT
SN110 Open Firmware $VERSION
============================

You need a computer with bash, python3, curl and ping (macOS or Linux),
on the same network as the SN110.

  1. Find the node's IP address (it is shown on the node's LCD).
  2. In this folder, run:

         ./tools/install.sh <node-ip>

     The installer reads Strand's base firmware from the node (this only
     reads), builds the new image and checks it. Then it shows what it
     will do and asks you to type "yes" before it changes anything.

     It writes only the node's MAIN bank (the firmware it boots). The
     BACKUP bank and the node's settings are not changed. Do not switch
     off the node while it flashes (about a minute). It reboots when it
     is done.

     A copy of Strand's firmware from your node is kept in this folder,
     in dump/bases/. Keep it: a later reinstall or restore uses it. When
     you unpack a newer release, copy the dump folder into the new folder.
     Running the installer again is safe; if the node already has this
     firmware, it changes nothing.

  To check without flashing:   DRY_RUN=1 ./tools/install.sh <node-ip>
  To go back to Strand's firmware:   ./tools/restore.sh <node-ip>

Documentation: https://hubie.github.io/sn110/
TXT

mkdir -p dist
rm -f "dist/$NAME.tar.gz"
# Fixed owner and sorted names, so the archive does not depend on who packed it
tar -C "$STAGE" -czf "dist/$NAME.tar.gz" \
    $(tar --version 2>/dev/null | grep -q GNU && echo --owner=0 --group=0 --sort=name) \
    "$NAME"
(cd dist && { shasum -a 256 "$NAME.tar.gz" 2>/dev/null || sha256sum "$NAME.tar.gz"; } > SHA256SUMS)

echo "✅ dist/$NAME.tar.gz"
tar -tzvf "dist/$NAME.tar.gz"
cat dist/SHA256SUMS
