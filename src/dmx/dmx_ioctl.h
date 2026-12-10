/*
 * SN110 DMX kernel driver ioctl interface
 *
 * Reverse-engineered from the dmxtst binary (bFLT, ARM7TDMI).
 * The NS7520 kernel driver uses a custom character device for each DMX port
 * (/dev/dmx0, /dev/dmx1) with a single ioctl for mode configuration.
 *
 * ioctl number: _IOW('d', 1, struct dmx_config) = 0x40106401
 *
 * Data I/O is via standard read()/write() of 512-byte DMX frames.
 * Blocking mode is controlled via FIONBIO (0x5421).
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef SN110_DMX_IOCTL_H
#define SN110_DMX_IOCTL_H

#include <stdint.h>

/*
 * 16-byte config struct passed to the DMX ioctl.
 *
 * Struct layout determined by tracing register/memory writes in dmxtst
 * for each mode (off, raw, tx, rx):
 *
 *   offset 0  (uint8_t):  mode       — 0=OFF, 1=TX, 2=RX, 3=RAW
 *   offset 1  (uint8_t):  flags      — always 0 in dmxtst
 *   offset 2  (uint16_t): buf_size   — 512 for TX, 0 for RX/RAW/OFF
 *   offset 4  (uint16_t): rate       — TX: milliseconds from one frame start to
 *                                     the next (the driver uses at least 25)
 *   offset 6  (char[8]):  label      — up to 8-char label from CLI
 *   offset 14 (uint8_t):  reserved   — always 0
 *   offset 15 (uint8_t):  pad        — struct padding
 */
struct dmx_config {
    uint8_t  mode;          /* DMX_MODE_OFF/TX/RX/RAW */
    uint8_t  flags;
    uint16_t buf_size;      /* 512 for TX mode */
    uint16_t rate;          /* TX: frame period in ms (min 25); 0 otherwise */
    char     label[8];
    uint8_t  reserved;
    uint8_t  pad;
};

/*
 * Construct the ioctl number at compile time.
 * On ARM Linux 2.0: _IOC(dir, type, nr, size)
 *   dir  = bits 30-31
 *   size = bits 16-29
 *   type = bits 8-15
 *   nr   = bits 0-7
 */
#define _IOC_WRITE  1
#define DMX_IOC_SET_CONFIG \
    ((_IOC_WRITE << 30) | (sizeof(struct dmx_config) << 16) | ('d' << 8) | 1)
/* = 0x40106401 */

/*
 * DMX output frame period. The driver sends the frame buffer again every
 * `rate` milliseconds, whether or not new data was written, and never faster
 * than every 25 ms. Measured on unit A (2026-12-09), both ports, 512 slots:
 *   rate 100 → 9.8 frames/s (the value dmxtst uses; far too slow for shows)
 *   rate  30 → 32.6 frames/s (what Strand's own lxnetdmx uses)
 *   rate  25 → 39.0 frames/s, no transmit errors (a 512-slot frame takes
 *              about 23 ms on the wire, so this is close to the DMX maximum)
 */
#define DMX_FRAME_PERIOD_MS  25

/* FIONBIO for blocking control */
#define SN110_FIONBIO  0x5421

#endif /* SN110_DMX_IOCTL_H */
