#!/bin/bash
# SN110 Open Firmware — Fetch Base Firmware Image
#
# Downloads the official Strand SN110 firmware image from the Internet
# Archive (Wayback Machine). This image is required as the base for
# building custom .chk flash images.
#
# The image is NOT distributed with this project (it is Strand/Philips
# copyrighted material). Users obtain their own copy by running this
# script, which downloads from the publicly archived copy.
#
# Usage: ./tools/fetch_base_image.sh
#
# The downloaded file is saved to dump/official-firmware/sn110-2_6_11.chk
# and verified against a known SHA-256 hash.
#
# ⚠️  Not used as an install base. Boards dated 2004 ship with v2.10.5, and
# whether the 2003 v2.6.11 kernel runs on them is untested. install.sh and
# restore.sh default to sn110-2_10_5.chk (extracted from a flash dump with
# tools/extract_chk.py) and refuse an image whose kernel is older than the
# device's. Keep this download for reference and analysis.
#
# Copyright (c) 2026 SN110 Open Firmware Contributors
# SPDX-License-Identifier: MIT

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
PROJECT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$PROJECT_DIR"

OUTPUT_DIR="dump/official-firmware"
OUTPUT_FILE="$OUTPUT_DIR/sn110-2_6_11.chk"
EXPECTED_SHA256="b1ef9b4cdf6761e5cacb846d2f2d567a35948a30f45611b6c85d52985c3aad15"
EXPECTED_SIZE=1803888

# Wayback Machine URL (archived 2003-12-14 from strandlighting.com)
# The if_ suffix returns the raw binary without Wayback HTML injection.
URL="https://web.archive.org/web/20031214090258if_/http://www.strandlighting.com:80/program_2003/lightpalette2.6.11_15/sn110-2_6_11.chk"

echo "╔══════════════════════════════════════════════╗"
echo "║  SN110 — Fetch Base Firmware Image            ║"
echo "╚══════════════════════════════════════════════╝"
echo ""

# ── Check if already downloaded ──────────────────────────────────────

if [ -f "$OUTPUT_FILE" ]; then
    ACTUAL_SHA256=$(shasum -a 256 "$OUTPUT_FILE" 2>/dev/null | cut -d' ' -f1 || \
                    sha256sum "$OUTPUT_FILE" 2>/dev/null | cut -d' ' -f1)
    if [ "$ACTUAL_SHA256" = "$EXPECTED_SHA256" ]; then
        echo "✅ Base image already exists and is verified:"
        echo "   $OUTPUT_FILE"
        exit 0
    else
        echo "⚠️  Existing file has wrong hash — re-downloading"
        echo "   Expected: $EXPECTED_SHA256"
        echo "   Got:      $ACTUAL_SHA256"
        echo ""
    fi
fi

# ── Download ─────────────────────────────────────────────────────────

echo "Downloading from Internet Archive..."
echo "  Source: Strand Lighting official firmware v2.6.11"
echo "  Archive date: 2003-12-14"
echo ""

mkdir -p "$OUTPUT_DIR"

if ! curl -# -L -o "$OUTPUT_FILE" "$URL"; then
    echo ""
    echo "❌ Download failed!"
    echo ""
    echo "   The Internet Archive may be temporarily unavailable."
    echo "   Try again later, or download manually from:"
    echo "   $URL"
    rm -f "$OUTPUT_FILE"
    exit 1
fi

# ── Verify ───────────────────────────────────────────────────────────

echo ""
echo "Verifying download..."

# Check size
ACTUAL_SIZE=$(wc -c < "$OUTPUT_FILE" | tr -d ' ')
if [ "$ACTUAL_SIZE" != "$EXPECTED_SIZE" ]; then
    echo "❌ Size mismatch!"
    echo "   Expected: $EXPECTED_SIZE bytes"
    echo "   Got:      $ACTUAL_SIZE bytes"
    echo ""
    echo "   The download may have been corrupted or intercepted."
    echo "   The file has been kept for inspection: $OUTPUT_FILE"
    exit 1
fi

# Check hash
ACTUAL_SHA256=$(shasum -a 256 "$OUTPUT_FILE" 2>/dev/null | cut -d' ' -f1 || \
                sha256sum "$OUTPUT_FILE" 2>/dev/null | cut -d' ' -f1)
if [ "$ACTUAL_SHA256" != "$EXPECTED_SHA256" ]; then
    echo "❌ SHA-256 mismatch!"
    echo "   Expected: $EXPECTED_SHA256"
    echo "   Got:      $ACTUAL_SHA256"
    echo ""
    echo "   The download may have been corrupted or tampered with."
    echo "   The file has been kept for inspection: $OUTPUT_FILE"
    exit 1
fi

# Verify .chk internal checksum
if python3 tools/make_chk.py --verify-only --base "$OUTPUT_FILE" > /dev/null 2>&1; then
    echo "  ✅ .chk checksum valid"
else
    echo "  ⚠️  .chk internal checksum could not be verified (non-fatal)"
fi

echo "  ✅ SHA-256 verified"
echo "  ✅ Size verified ($ACTUAL_SIZE bytes)"
echo ""
echo "✅ Base image saved to: $OUTPUT_FILE"
echo ""
echo "⚠️  Reference only: do NOT use this as an install base on a board running"
echo "   newer firmware (check with: python3 tools/make_chk.py --check-device <ip>"
echo "   --base $OUTPUT_FILE)."
