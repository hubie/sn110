#!/bin/bash
# SN110 Open Firmware — Restore Original Firmware
#
# Runs on your COMPUTER to restore the original Strand firmware by
# flashing the official .chk image to the device.
#
# Usage: ./tools/restore.sh [ip_address]
#        Default IP: 192.168.0.71
#
# This uses the same flash update mechanism as install.sh — uploading
# the original .chk to the device and running the standard erase/write/
# verify/reboot sequence. Changes persist across power cycles.
#
# Copyright (c) 2026 SN110 Open Firmware Contributors
# SPDX-License-Identifier: MIT

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$PROJECT_DIR"

IP="${1:-192.168.0.71}"
ORIGINAL_CHK="dump/official-firmware/sn110-2_6_11.chk"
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
    echo "   Download it with:  ./tools/fetch_base_image.sh"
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
echo "Step 1/5: Verifying image checksum..."
if ! python3 tools/make_chk.py --base "$ORIGINAL_CHK" --verify-only; then
    echo "  ❌ Checksum verification failed!"
    exit 1
fi

# ── Prepare device (free space for upload) ──────────────────────────

echo ""
echo "Step 2/5: Preparing device for upload..."
echo "  Freeing space on device RAM filesystem..."

PREP_SCRIPT='echo sn110: Preparing for firmware restore...
rm /tmp/install.arm
rm /usr/bin/lxnetdmx
rm /usr/bin/mount
rm /usr/bin/route
rm /usr/bin/pump
rm /usr/bin/ifconfig
rm /sbin/httpd
rm /usr/bin/dmxtst
rm /usr/bin/selftst
echo sn110: Space freed, ready for firmware upload.'

printf '%s\n' "$PREP_SCRIPT" | curl -s -T - \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/install.sh"

echo "trigger" | curl -s -T - \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/install.arm"

echo "  Waiting for device to free space (~15 seconds)..."
sleep 15
echo "  ✅ Device prepared"

# ── Upload .chk to device ──────────────────────────────────────────

echo ""
echo "Step 3/5: Uploading original firmware to device ($CHK_SIZE bytes)..."
echo "  This may take a moment over a slow link..."
if curl -s -T "$ORIGINAL_CHK" \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/sn110.chk"; then
    echo "  ✅ Firmware uploaded to /tmp/sn110.chk"
else
    echo "  ❌ Upload failed!"
    exit 1
fi

# Verify upload by downloading back and comparing checksum
echo ""
echo "Step 4/5: Verifying upload integrity..."
VERIFY_TMP=$(mktemp)
trap "rm -f '$VERIFY_TMP'" EXIT
if curl -s -o "$VERIFY_TMP" \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/sn110.chk"; then
    VERIFY_SIZE=$(wc -c < "$VERIFY_TMP" | tr -d ' ')
    if [ "$VERIFY_SIZE" != "$CHK_SIZE" ]; then
        echo "  ❌ Size mismatch: uploaded $CHK_SIZE bytes, device has $VERIFY_SIZE bytes"
        echo "     The FTP transfer may have corrupted the file."
        exit 1
    fi
    if cmp -s "$ORIGINAL_CHK" "$VERIFY_TMP"; then
        echo "  ✅ Upload verified (byte-for-byte match)"
    else
        echo "  ❌ Upload verification failed: file on device differs from local copy!"
        echo "     The FTP transfer corrupted the file. Do NOT flash."
        exit 1
    fi
else
    echo "  ⚠️  Could not download file back for verification — proceeding with caution"
fi

# ── Trigger flash update ────────────────────────────────────────────

echo ""
echo "Step 5/5: Triggering flash restore..."

FLASH_SCRIPT='echo sn110: Restoring original firmware...
rm /tmp/install.arm
if exists /usr/bin/sn110lcd /usr/bin/sn110lcd /dev/lcd0 usermsg Restoring firmware. DO_NOT_POWER_OFF!
echo sn110: Validating checksum...
nodecfg checksum /tmp/sn110.chk
if !ok goto FlashFail
echo sn110: Erasing flash...
eflash /dev/blk5
echo sn110: Verifying erase...
vflash . /dev/blk5
if !ok goto FlashFail
echo sn110: Writing flash...
wflash /tmp/sn110.chk /dev/blk5
echo sn110: Verifying write...
vflash /tmp/sn110.chk /dev/blk5
if !ok goto FlashFail
echo sn110: Restore complete! Rebooting...
if exists /usr/bin/sn110lcd /usr/bin/sn110lcd /dev/lcd0 usermsg Restore_complete! Rebooting...
sleep 2
/bin/sh /cgi-bin/reboot.cgi
goto End
FlashFail:
echo sn110: *** FLASH FAILED — aborting, do NOT reboot ***
if exists /usr/bin/sn110lcd /usr/bin/sn110lcd /dev/lcd0 usermsg FLASH_FAILED! See_console.
End:'

printf '%s\n' "$FLASH_SCRIPT" | curl -s -T - \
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
echo "  The device will erase, write, verify, and reboot."
echo "  This takes about 30-60 seconds."
echo ""
echo "  After reboot, the original Strand firmware will be running."
echo "  To verify: telnet $IP"
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
