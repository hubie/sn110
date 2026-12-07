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
#     1. Builds a custom .chk image: our daemon replaces lxnetdmx, and the
#        web UI (cgi_config, CGI scripts, index.html) is added
#     2. Uploads it to the device via FTP to /tmp/sn110.chk
#     3. Triggers the device's standard flash update mechanism (flashsw.sh)
#        which erases, writes, and verifies the flash partition, then reboots
#
#   After reboot, the device runs our firmware permanently.
#
#   The original .chk image is required as a base (for the kernel and other
#   filesystem contents). It is expected at dump/official-firmware/sn110-2_10_5.chk
#   (override with BASE_CHK=...).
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
BASE_CHK="${BASE_CHK:-dump/official-firmware/sn110-2_10_5.chk}"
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

if [ ! -f "build/cgi_config.bflt" ]; then
    echo "❌ Web UI binary not found: build/cgi_config.bflt"
    echo "   Build it first:  make docker-cgi-bflt"
    exit 1
fi

if [ ! -f "$BASE_CHK" ]; then
    echo "❌ Base firmware image not found: $BASE_CHK"
    echo "   This file is required to build the flash image."
    echo ""
    echo "   Extract it from a JTAG flash dump of a working SN110:"
    echo "     python3 tools/extract_chk.py <flash_dump.bin>"
    echo "   (see docs/recovery/jtag-recovery.md). Do NOT substitute the public"
    echo "   v2.6.11 image unless the device itself runs v2.6.11."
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
echo "  To restore original firmware: ./tools/restore.sh $IP"
echo "━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━━"
