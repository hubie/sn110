#!/bin/bash
# SN110 Open Firmware — Restore Original Firmware
#
# Runs on your COMPUTER to restore the original Strand firmware by
# flashing the official .chk image to the device.
#
# Usage: ./tools/restore.sh [ip_address]
#        YES=1 ./tools/restore.sh <ip>   do not ask before flashing
#        Default IP: 192.168.0.71 (the Strand factory default)
#
# Writes the MAIN bank only; the BACKUP bank is never written. Safe to run
# again: if the main bank already holds Strand firmware, nothing changes.
#
# This drives the factory's own two-phase install protocol (swinstal.sh
# + flashsw.sh) to flash the original .chk image back to the device.
# Changes persist across power cycles.
#
# By default the Strand image comes from the node itself
# (tools/fetch_device_base.py): the node's original Strand firmware (the
# first Strand image seen in its main bank, saved in ~/.sn110/bases/<mac>/),
# or else the Strand firmware the current install was built on, from a saved
# copy or the backup bank.
# Set ORIGINAL_CHK=<file.chk> to use an image you already have. Before
# flashing, the device's /proc/version is
# checked over telnet: as a precaution, an image with an older kernel than
# the device's is refused.
#
# Copyright (c) 2026 SN110 Open Firmware Contributors
# SPDX-License-Identifier: MIT

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$PROJECT_DIR"

IP="${1:-192.168.0.71}"
if [ -n "$ORIGINAL_CHK" ]; then
    FETCH_BASE=0
else
    FETCH_BASE=1
    ORIGINAL_CHK="build/device-base.chk"
fi
STATUS="build/node-status.txt"
FTP_USER="anonymous"
FTP_PASS="anonymous"

echo "╔══════════════════════════════════════════════╗"
echo "║  SN110 Open Firmware — Restore Original      ║"
echo "╚══════════════════════════════════════════════╝"
echo ""
echo "  Device:   $IP"
if [ "$FETCH_BASE" = 1 ]; then
    echo "  Image:    Strand firmware read from the device → $ORIGINAL_CHK"
else
    echo "  Image:    $ORIGINAL_CHK"
fi
echo ""

# ── Pre-flight checks ──────────────────────────────────────────────

if [ "$FETCH_BASE" = 1 ] && [ ! -f "build/flashread.bflt" ]; then
    echo "❌ build/flashread.bflt not found (needed to read the image from the device)"
    echo "   Build it first:  make docker-flashread-bflt"
    echo "   (or use a release bundle: https://github.com/hubie/sn110/releases)"
    exit 1
fi

if [ "$FETCH_BASE" = 0 ] && [ ! -f "$ORIGINAL_CHK" ]; then
    echo "❌ Original firmware image not found: $ORIGINAL_CHK"
    exit 1
fi

echo ""
echo "Checking connectivity..."
if ! ping -c 1 -W 3 "$IP" > /dev/null 2>&1; then
    echo "❌ Cannot reach $IP"
    exit 1
fi
echo "  ✅ Device reachable"

# ── Base image from the device itself ───────────────────────────────

if [ "$FETCH_BASE" = 1 ]; then
    echo ""
    echo "Reading the base firmware from the device..."
    rm -f "$STATUS"
    if ! python3 tools/fetch_device_base.py "$IP" --purpose restore --output "$ORIGINAL_CHK" --status "$STATUS"; then
        echo "  ❌ Could not get a Strand image for this node."
        echo "     To use an image you already have:  ORIGINAL_CHK=<file.chk> $0 $IP"
        exit 1
    fi
    . "$STATUS"
    if [ "$NODE_MAIN_KIND" = strand ]; then
        echo ""
        echo "✅ The node's main bank already holds $NODE_MAIN_DESC. Nothing to do."
        exit 0
    fi
fi

CHK_SIZE=$(wc -c < "$ORIGINAL_CHK" | tr -d ' ')
echo "  Image size: $CHK_SIZE bytes"

# ── Verify .chk checksum ───────────────────────────────────────────

echo ""
echo "Step 1/4: Verifying image checksum..."
if ! python3 tools/make_chk.py --base "$ORIGINAL_CHK" --verify-only; then
    echo "  ❌ Checksum verification failed!"
    exit 1
fi

echo ""
echo "Checking image kernel against the device's kernel..."
if ! python3 tools/make_chk.py --base "$ORIGINAL_CHK" --check-device "$IP"; then
    echo "  ❌ Refusing to flash (see above)."
    exit 1
fi

echo ""
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo "  This will:"
if [ "$FETCH_BASE" = 1 ]; then
    echo "    • write $NODE_BASE_DESC to the node's MAIN bank"
    echo "      replacing: $NODE_MAIN_DESC"
else
    echo "    • write $ORIGINAL_CHK to the node's MAIN bank"
fi
echo "    • leave the BACKUP bank unchanged${NODE_BACKUP_DESC:+ ($NODE_BACKUP_DESC)}"
echo "    • leave the node's settings unchanged"
echo "    • reboot the node (about a minute; do not switch it off)"
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"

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

echo ""
echo "Step 2/4: Freeing device RAM (factory swinstal.sh Phase 1)..."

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

# ── Upload .chk to device ──────────────────────────────────────────

echo ""
echo "Step 3/4: Uploading original firmware ($CHK_SIZE bytes)..."
echo "  This may take a moment over a slow link..."
if curl -s -T "$ORIGINAL_CHK" \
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
    if cmp -s "$ORIGINAL_CHK" "$VERIFY_TMP"; then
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

echo "  ✅ Flash restore triggered"

# ── Done ────────────────────────────────────────────────────────────

echo ""
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo "  ⚠️  DO NOT power off the device during flashing!"
echo ""
echo "  The factory flashsw.sh is now running on the device."
echo "  It will erase, write, verify, and reboot (~30-60 seconds)."
echo ""
echo "  After reboot, the original Strand firmware will be running."
echo "  To verify: telnet $IP"
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
