#!/bin/bash
# SN110 Open Firmware — Restore Original Firmware
#
# Runs on your COMPUTER to restore the original Strand firmware by
# flashing the official .chk image to the device.
#
# Usage: ./tools/restore.sh [ip_address]
#        Default IP: 192.168.0.71
#
# This drives the factory's own two-phase install protocol (swinstal.sh
# + flashsw.sh) to flash the original .chk image back to the device.
# Changes persist across power cycles.
#
# The image defaults to dump/official-firmware/sn110-2_10_5.chk (override
# with ORIGINAL_CHK=...). Before flashing, the device's /proc/version is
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
ORIGINAL_CHK="${ORIGINAL_CHK:-dump/official-firmware/sn110-2_10_5.chk}"
FTP_USER="anonymous"
FTP_PASS="anonymous"

echo "╔══════════════════════════════════════════════╗"
echo "║  SN110 Open Firmware — Restore Original      ║"
echo "╚══════════════════════════════════════════════╝"
echo ""
echo "  Device:   $IP"
echo "  Image:    $ORIGINAL_CHK"
echo ""

# ── Pre-flight checks ──────────────────────────────────────────────

if [ ! -f "$ORIGINAL_CHK" ]; then
    echo "❌ Original firmware image not found: $ORIGINAL_CHK"
    echo ""
    echo "   Extract it from a JTAG flash dump of a working SN110:"
    echo "     python3 tools/extract_chk.py <flash_dump.bin>"
    echo "   Do NOT substitute the public v2.6.11 image unless the device"
    echo "   itself runs v2.6.11."
    exit 1
fi

CHK_SIZE=$(wc -c < "$ORIGINAL_CHK" | tr -d ' ')
echo "  Image size: $CHK_SIZE bytes"

echo ""
echo "Checking connectivity..."
if ! ping -c 1 -W 3 "$IP" > /dev/null 2>&1; then
    echo "❌ Cannot reach $IP"
    exit 1
fi
echo "  ✅ Device reachable"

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
