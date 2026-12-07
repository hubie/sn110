#!/bin/bash
# SN110 Open Firmware — Flash Install Script
#
# Runs on your COMPUTER (not the device) to permanently install the
# open firmware. Survives power cycles and reboots.
#
# Usage: ./tools/install.sh [ip_address]
#        Default IP: 192.168.0.71
#
# How it works:
#
#   The SN110's Minix filesystem is decompressed from flash into RAM at
#   boot. All file-level operations (cp, rm, chmod) only modify the RAM
#   copy — changes are lost on reboot. The ONLY way to persist changes
#   is to rewrite the entire flash partition using a .chk firmware image.
#
#   This script:
#     1. Builds a custom .chk image (replacing lxnetdmx with our firmware)
#     2. Uploads it to the device via FTP to /tmp/sn110.chk
#     3. Triggers the device's standard flash update mechanism (flashsw.sh)
#        which erases, writes, and verifies the flash partition, then reboots
#
#   After reboot, the device runs our firmware permanently.
#
#   The original .chk image is required as a base (for the kernel and other
#   filesystem contents). It is expected at dump/official-firmware/sn110-2_6_11.chk.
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
BASE_CHK="dump/official-firmware/sn110-2_6_11.chk"
CUSTOM_CHK="build/sn110-custom.chk"
BACKUP_DIR="dump/firmware/usr/bin"
BACKUP_FILE="$BACKUP_DIR/lxnetdmx"
FTP_USER="anonymous"
FTP_PASS="anonymous"

echo "╔══════════════════════════════════════════════╗"
echo "║  SN110 Open Firmware — Flash Install          ║"
echo "╚══════════════════════════════════════════════╝"
echo ""
echo "  Device:   $IP"
echo "  Binary:   $BINARY"
echo "  Base:     $BASE_CHK"
echo ""

# ── Pre-flight checks ──────────────────────────────────────────────

if [ ! -f "$BINARY" ]; then
    echo "❌ Firmware binary not found: $BINARY"
    echo "   Build it first:  make docker-bflt"
    exit 1
fi

if [ ! -f "$BASE_CHK" ]; then
    echo "❌ Base firmware image not found: $BASE_CHK"
    echo "   This file is required to build the flash image."
    echo ""
    echo "   Download it with:  ./tools/fetch_base_image.sh"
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
    echo "     sudo ip addr add 192.168.0.100/24 dev en7"
    echo "   or (macOS):"
    echo "     sudo ifconfig en7 alias 192.168.0.100 255.255.255.0"
    exit 1
fi
echo "  ✅ Device reachable"

# ── Backup original firmware (local copy) ───────────────────────────

echo ""
if [ -f "$BACKUP_FILE" ]; then
    echo "✅ Local backup already exists: $BACKUP_FILE"
else
    echo "Downloading original firmware binary as backup..."
    mkdir -p "$BACKUP_DIR"
    if curl -s -o "$BACKUP_FILE" "ftp://$FTP_USER:$FTP_PASS@$IP/usr/bin/lxnetdmx"; then
        DL_SIZE=$(wc -c < "$BACKUP_FILE" | tr -d ' ')
        echo "  ✅ Downloaded $DL_SIZE bytes → $BACKUP_FILE"
    else
        echo "  ⚠️  Download failed — proceeding without local backup"
    fi
fi

# ── Build custom .chk image ─────────────────────────────────────────

echo ""
echo "Step 1/5: Building flash image..."
if ! python3 tools/make_chk.py \
        --base "$BASE_CHK" \
        --firmware "$BINARY" \
        --output "$CUSTOM_CHK"; then
    echo "  ❌ Failed to build .chk image!"
    exit 1
fi

CHK_SIZE=$(wc -c < "$CUSTOM_CHK" | tr -d ' ')

# ── Prepare device (free space for upload) ──────────────────────────
#
# The device's RAM filesystem (~2.9 MB) is nearly full. We must free
# space before uploading the 1.8 MB .chk image. This mirrors what
# Strand's /usr/bin/mkspace.sh does: delete large binaries that are
# only needed for normal operation, not for flashing.
#
# This uses the /etc/rc install trigger mechanism to run a small prep
# script on the device, then waits for it to complete before uploading.
# The deleted files are restored from flash on the next reboot.

echo ""
echo "Step 2/5: Preparing device for upload..."
echo "  Freeing space on device RAM filesystem..."

PREP_SCRIPT='echo sn110: Preparing for firmware upload...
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

# ── Upload .chk to device ───────────────────────────────────────────

echo ""
echo "Step 3/5: Uploading flash image to device ($CHK_SIZE bytes)..."
echo "  This may take a moment over a slow link..."
if curl -s -T "$CUSTOM_CHK" \
     -u "$FTP_USER:$FTP_PASS" \
     "ftp://$IP/tmp/sn110.chk"; then
    echo "  ✅ Flash image uploaded to /tmp/sn110.chk"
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
    if cmp -s "$CUSTOM_CHK" "$VERIFY_TMP"; then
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
#
# Upload a script that runs the standard Strand flash update flow:
#   1. Validate checksum (nodecfg checksum)
#   2. Erase flash partition (eflash)
#   3. Write image to flash (wflash)
#   4. Verify write (vflash)
#   5. Reboot
#
# We use the /etc/rc install trigger mechanism to run it.

echo ""
echo "Step 5/5: Triggering flash update..."

FLASH_SCRIPT='echo sn110: Flash update starting...
rm /tmp/install.arm
if exists /usr/bin/sn110lcd /usr/bin/sn110lcd /dev/lcd0 usermsg Flashing firmware. DO_NOT_POWER_OFF!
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
echo sn110: Flash complete! Rebooting...
if exists /usr/bin/sn110lcd /usr/bin/sn110lcd /dev/lcd0 usermsg Flash_complete! Rebooting...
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

echo "  ✅ Flash update triggered"

# ── Done ────────────────────────────────────────────────────────────

echo ""
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
echo "  ⚠️  DO NOT power off the device during flashing!"
echo ""
echo "  The device is now:"
echo "    1. Validating the firmware image checksum"
echo "    2. Erasing the flash partition"
echo "    3. Writing the new firmware to flash"
echo "    4. Verifying the write"
echo "    5. Rebooting"
echo ""
echo "  This takes about 30-60 seconds. The device LCD will"
echo "  show status messages. After reboot, the open firmware"
echo "  will be running permanently."
echo ""
echo "  To verify after reboot: telnet $IP"
echo "  To restore original firmware: ./tools/restore.sh $IP"
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
