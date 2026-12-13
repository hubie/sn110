#!/bin/bash
# SN110 Open Firmware — Flash Install Script
#
# Runs on your COMPUTER (not the device) to permanently install the
# open firmware. Survives power cycles and reboots.
#
# Usage: ./tools/install.sh [ip_address]
#        DRY_RUN=1 ./tools/install.sh <ip>   build and check only, do not flash
#        YES=1 ./tools/install.sh <ip>       do not ask before flashing
#        ALLOW_UNTESTED_BASE=1 ...           allow a Strand version that the
#                                            firmware has not been tested on
#        Default IP: 192.168.0.71 (the Strand factory default)
#
# Safe to run again: if the node already runs exactly this image, the
# script says so and changes nothing.
#
# How it works:
#
#   The SN110's Minix filesystem is decompressed from flash into RAM at
#   boot. All file-level operations (cp, rm, chmod) only modify the RAM
#   copy — changes are lost on reboot. The ONLY way to persist changes
#   is to rewrite the entire flash partition using a .chk firmware image.
#
#   This script:
#     1. Builds a custom .chk image: our daemon replaces lxnetdmx, and the
#        web UI (cgi_config, CGI scripts, index.html) is added
#     2. Uploads it to the device via FTP to /tmp/sn110.chk
#     3. Triggers the device's standard flash update mechanism (flashsw.sh)
#        which erases, writes, and verifies the flash partition, then reboots
#
#   After reboot, the device runs our firmware permanently.
#
#   The node has two firmware banks. The MAIN bank holds the firmware it
#   boots; installs write only there. The BACKUP bank holds a spare copy
#   (normally the factory firmware) and is never written.
#
#   Strand's original .chk image is the base (for the kernel and other
#   filesystem contents). By default it is read from the node itself
#   (tools/fetch_device_base.py), so no JTAG dump is needed. A copy of every
#   Strand image found is kept in ~/.sn110/bases/<mac>/, so a reinstall
#   builds on the same Strand firmware as the first install. To use an
#   image you already have, set BASE_CHK=<file.chk>.
#
#   As a precaution, the base kernel must be at least as new as the device's
#   (an older kernel may not support newer boards, and the bootloader would
#   start it anyway). This script checks the device's /proc/version over
#   telnet and refuses to flash an older kernel.
#
#   To restore the original firmware: ./tools/restore.sh <ip>
#
# Copyright (c) 2026 SN110 Open Firmware Contributors
# SPDX-License-Identifier: MIT

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$PROJECT_DIR"

IP="${1:-192.168.0.71}"
BINARY="build/sn110dmx.bflt"
if [ -n "$BASE_CHK" ]; then
    FETCH_BASE=0
else
    FETCH_BASE=1
    BASE_CHK="build/device-base.chk"
fi
CUSTOM_CHK="build/sn110-custom.chk"
MAIN_BANK="build/node-main-bank.bin"
STATUS="build/node-status.txt"
FTP_USER="anonymous"
FTP_PASS="anonymous"

echo "╔══════════════════════════════════════════════╗"
echo "║  SN110 Open Firmware — Flash Install          ║"
echo "╚══════════════════════════════════════════════╝"
echo ""
echo "  Device:   $IP"
echo "  Binary:   $BINARY"
if [ "$FETCH_BASE" = 1 ]; then
    echo "  Base:     read from the device → $BASE_CHK"
else
    echo "  Base:     $BASE_CHK"
fi
echo ""

# ── Pre-flight checks ──────────────────────────────────────────────

if [ ! -f "$BINARY" ]; then
    echo "❌ Firmware binary not found: $BINARY"
    echo "   Build it first:  make docker-bflt"
    echo "   (or use a release bundle: https://github.com/hubie/sn110/releases)"
    exit 1
fi

if [ ! -f "build/cgi_config.bflt" ]; then
    echo "❌ Web UI binary not found: build/cgi_config.bflt"
    echo "   Build it first:  make docker-cgi-bflt"
    echo "   (or use a release bundle: https://github.com/hubie/sn110/releases)"
    exit 1
fi

if [ "$FETCH_BASE" = 1 ] && [ ! -f "build/flashread.bflt" ]; then
    echo "❌ build/flashread.bflt not found (needed to read the base image from the device)"
    echo "   Build it first:  make docker-flashread-bflt"
    echo "   (or use a release bundle: https://github.com/hubie/sn110/releases)"
    exit 1
fi

if [ "$FETCH_BASE" = 0 ] && [ ! -f "$BASE_CHK" ]; then
    echo "❌ Base firmware image not found: $BASE_CHK"
    exit 1
fi

BINARY_SIZE=$(wc -c < "$BINARY" | tr -d ' ')
echo "  FW size:  $BINARY_SIZE bytes"
echo ""

echo "Checking connectivity..."
if ! ping -c 1 -W 3 "$IP" > /dev/null 2>&1; then
    echo "❌ Cannot reach $IP"
    echo ""
    echo "   If you're on a different subnet, add a route:"
    echo "     sudo ip addr add 192.168.0.100/24 dev <interface>"
    echo "   or (macOS):"
    echo "     sudo ifconfig <interface> alias 192.168.0.100 255.255.255.0"
    exit 1
fi
echo "  ✅ Device reachable"

# ── Base image from the device itself ───────────────────────────────

if [ "$FETCH_BASE" = 1 ]; then
    echo ""
    echo "Reading the base firmware from the device..."
    rm -f "$MAIN_BANK" "$STATUS"
    if ! python3 tools/fetch_device_base.py "$IP" --output "$BASE_CHK" \
            --main-bank-out "$MAIN_BANK" --status "$STATUS"; then
        echo "  ❌ Could not get a base image from the device."
        echo "     To use an image you already have:  BASE_CHK=<file.chk> $0 $IP"
        exit 1
    fi
    . "$STATUS"
fi

# ── Build custom .chk image ─────────────────────────────────────────

echo ""
echo "Step 1/4: Building flash image..."
if ! python3 tools/make_chk.py \
        --base "$BASE_CHK" \
        --firmware "$BINARY" \
        --with-web \
        --output "$CUSTOM_CHK"; then
    echo "  ❌ Failed to build .chk image!"
    exit 1
fi

CHK_SIZE=$(wc -c < "$CUSTOM_CHK" | tr -d ' ')

# ── Kernel compatibility guard ──────────────────────────────────────

echo ""
echo "Checking image kernel against the device's kernel..."
if ! python3 tools/make_chk.py --base "$CUSTOM_CHK" --check-device "$IP"; then
    echo "  ❌ Refusing to flash (see above)."
    exit 1
fi

# ── Tested Strand version? ──────────────────────────────────────────
#
# The firmware relies on Strand's kernel drivers (DMX, LCD) and boot
# scripts. Only Strand versions listed in make_chk.py TESTED_BASES are known
# to work.

echo ""
echo "Checking the Strand version against the tested list..."
UNTESTED=0
if ! python3 tools/make_chk.py --base "$BASE_CHK" --check-tested; then
    if [ "${ALLOW_UNTESTED_BASE:-0}" = 1 ]; then
        UNTESTED=1
        echo "     ALLOW_UNTESTED_BASE=1: continuing anyway."
    else
        echo "  ❌ Refusing to install on an untested Strand version."
        echo "     The node may not work correctly afterwards. If you want to try it"
        echo "     (and can recover the node with ./tools/restore.sh), run again with"
        echo "     ALLOW_UNTESTED_BASE=1, and please report the result."
        exit 1
    fi
fi

# ── Already installed? ──────────────────────────────────────────────

if [ "$FETCH_BASE" = 1 ] && python3 - "$MAIN_BANK" "$CUSTOM_CHK" <<'PY'
import sys
bank = open(sys.argv[1], 'rb').read()
image = open(sys.argv[2], 'rb').read()
same = bank[:len(image)] == image and bank[len(image):].count(0xFF) == len(bank) - len(image)
sys.exit(0 if same else 1)
PY
then
    echo ""
    echo "✅ The node's main bank already holds exactly this image. Nothing to do."
    exit 0
fi

# ── What will happen ────────────────────────────────────────────────

FW_VERSION=$(cat VERSION 2>/dev/null || sed -n 's/^#define FW_VERSION "\(.*\)"/v\1/p' src/common.h 2>/dev/null)
echo ""
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo "  This will:"
echo "    • write SN110 Open Firmware ${FW_VERSION:-(unknown version)} to the node's"
echo "      MAIN bank (the firmware it boots)"
if [ "$FETCH_BASE" = 1 ]; then
    echo "      replacing: $NODE_MAIN_DESC"
    echo "      built on:  $NODE_BASE_DESC"
    echo "                 ($NODE_BASE_WHY)"
else
    echo "      built on:  $BASE_CHK"
fi
echo "    • leave the BACKUP bank unchanged${NODE_BACKUP_DESC:+ ($NODE_BACKUP_DESC)}"
echo "    • leave the node's settings unchanged"
echo "    • reboot the node (about a minute; do not switch it off)"
if [ "$UNTESTED" = 1 ]; then
    echo ""
    echo "  ⚠️  UNTESTED: the firmware has not been tested on this Strand version."
    echo "     If the node misbehaves, go back with ./tools/restore.sh $IP"
fi
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"

if [ "${DRY_RUN:-0}" = 1 ]; then
    echo ""
    echo "DRY_RUN=1: image built and checked ($CUSTOM_CHK). Nothing was flashed."
    exit 0
fi

# ── Confirm ─────────────────────────────────────────────────────────
# Set YES=1 to skip the question (for scripts). Without a terminal and
# without YES=1, nothing is flashed.
confirm() {
    if [ "${YES:-0}" = 1 ]; then
        return 0
    fi
    if [ ! -t 0 ] && [ ! -e /dev/tty ]; then
        echo "  No terminal to ask on. Run with YES=1 to continue without asking."
        exit 1
    fi
    printf '  Type "yes" to continue: '
    { read -r answer < /dev/tty; } 2>/dev/null || answer=""
    if [ "$answer" != "yes" ]; then
        echo "  Stopped. Nothing was changed."
        exit 1
    fi
}

confirm

# The reboot at the end of the flash is done by the kernel that runs now. On
# Strand's own kernel it can hang until the node is switched off and on, so
# repair that kernel's hard_reset_now() in RAM first (tools/live_reboot_fix.py;
# nothing in flash changes). The new image's kernel is repaired by make_chk.py.
echo ""
if [ -f build/rebootfix.bflt ]; then
    python3 tools/live_reboot_fix.py "$IP" || true
else
    echo "  ⚠️  build/rebootfix.bflt not found: the reboot after the flash may hang"
    echo "     (build it with: make docker-rebootfix-bflt)"
fi

# ── Flash using factory install mechanism ──────────────────────────
#
# The device has a two-phase install protocol (swinstal.sh + flashsw.sh):
#
#   Phase 1: Trigger swinstal.sh → frees RAM space, shows LCD prompt
#            (does NOT kill processes — /etc/rc loop stays alive)
#   Phase 2: Upload .chk, create gate file, trigger again → flashes
#            (kills processes, validates, erases, writes, verifies, reboots)
#
# We drive this factory protocol exactly as Strand intended. The device-
# side scripts handle all safety checks (checksum, erase verify, write
# verify). Files deleted from RAM are restored from flash on reboot.

echo ""
echo "Step 2/4: Freeing device RAM (factory swinstal.sh Phase 1)..."

# Upload swinstal.sh as /tmp/install.sh and trigger it.
# Phase 1 (no /tmp/swflash.sh present): frees space, shows LCD message.
# Remove any stale gate file so swinstal.sh runs Phase 1 (a list request
# carries the DELE; uploading here would re-create the gate file instead).
curl -s -o /dev/null -u "$FTP_USER:$FTP_PASS" "ftp://$IP/tmp/" -Q "DELE /tmp/swflash.sh" 2>/dev/null || true
if curl -s -l -u "$FTP_USER:$FTP_PASS" "ftp://$IP/tmp/" | tr -d '\r' | grep -qx 'swflash.sh'; then
    echo "  ❌ Could not remove stale /tmp/swflash.sh — aborting"
    exit 1
fi
printf '/bin/sh /usr/bin/swinstal.sh\n' | curl -s -T - \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/install.sh"

echo "trigger" | curl -s -T - \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/install.arm"

echo "  Waiting for device to free space (~20 seconds)..."
echo "  (LCD will show 'Waiting for transfer of install file')"
sleep 20
echo "  ✅ Device ready for upload"

# ── Upload .chk to device ───────────────────────────────────────────

echo ""
echo "Step 3/4: Uploading flash image ($CHK_SIZE bytes)..."
echo "  This may take a moment over a slow link..."
if curl -s -T "$CUSTOM_CHK" \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/sn110.chk"; then
    echo "  ✅ Uploaded to /tmp/sn110.chk"
else
    echo "  ❌ Upload failed!"
    exit 1
fi

# Verify upload
VERIFY_TMP=$(mktemp)
trap "rm -f '$VERIFY_TMP'" EXIT
if curl -s -o "$VERIFY_TMP" \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/sn110.chk"; then
    VERIFY_SIZE=$(wc -c < "$VERIFY_TMP" | tr -d ' ')
    if [ "$VERIFY_SIZE" != "$CHK_SIZE" ]; then
        echo "  ❌ Size mismatch: uploaded $CHK_SIZE, device has $VERIFY_SIZE"
        exit 1
    fi
    if cmp -s "$CUSTOM_CHK" "$VERIFY_TMP"; then
        echo "  ✅ Upload verified (byte-for-byte match)"
    else
        echo "  ❌ Upload corrupted! Do NOT flash."
        exit 1
    fi
else
    echo "  ⚠️  Could not verify upload — proceeding with caution"
fi

# ── Trigger Phase 2: flash ──────────────────────────────────────────
#
# Create the gate file (/tmp/swflash.sh) so swinstal.sh enters Phase 2,
# then re-trigger. Phase 2 runs: nodecfg kill all → flashsw.sh
# (checksum → erase → write → verify → reboot).

echo ""
echo "Step 4/4: Triggering flash (factory swinstal.sh Phase 2)..."

echo "gate" | curl -s -T - \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/swflash.sh"

printf '/bin/sh /usr/bin/swinstal.sh\n' | curl -s -T - \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/install.sh"

echo "trigger" | curl -s -T - \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/install.arm"

echo "  ✅ Flash update triggered"

# ── Done ────────────────────────────────────────────────────────────

echo ""
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo "  ⚠️  DO NOT power off the device during flashing!"
echo ""
echo "  The factory flashsw.sh is now running on the device:"
echo "    1. Validating the firmware image checksum"
echo "    2. Erasing the flash partition"
echo "    3. Writing the new firmware to flash"
echo "    4. Verifying the write"
echo "    5. Rebooting"
echo ""
echo "  This takes about 30-60 seconds. The LCD will show"
echo "  'Operating Software installing. Please wait...'"
echo ""
echo "  To verify after reboot: telnet $IP"
echo "  To go back to Strand's firmware: ./tools/restore.sh $IP"
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
