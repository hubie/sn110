#!/bin/sh
#==============================================================================
# SN110 Open Firmware — Device Flash Script (Reference Copy)
#
# This is a REFERENCE copy of the script that runs on the device during a
# flash install. The actual script is generated inline by tools/install.sh
# and uploaded to /tmp/install.sh on the device.
#
# The /etc/rc boot script checks every 10 seconds for /tmp/install.arm;
# when found, it runs /tmp/install.sh (this script).
#
# This script performs the standard Strand flash update sequence:
#   1. Validate the .chk image checksum
#   2. Erase the main flash partition (/dev/blk5)
#   3. Write the new firmware image to flash
#   4. Verify the write matches the image
#   5. Reboot into the new firmware
#
# Prerequisites (uploaded by host deploy script before triggering):
#   /tmp/sn110.chk   — firmware image (.chk format)
#   /tmp/install.sh  — this script
#   /tmp/install.arm — trigger file
#
# ⚠️  DO NOT POWER OFF DURING FLASH — the device will be unbootable!
#     (Recovery via BOOTP/TFTP is possible but not convenient.)
#
# Copyright (c) 2026 SN110 Open Firmware Contributors
# SPDX-License-Identifier: MIT
#==============================================================================

echo sn110: Flash update starting...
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
End:
