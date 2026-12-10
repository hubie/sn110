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
 *                                     the next (the driver uses at least 25;
 *                                     see dmx_period_ms())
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
 * period, whether or not new data was written. It counts in ticks of
 * 5.12 ms and uses rate / 5 ticks (rounded down), at least 5 ticks.
 * Measured on unit A (2026-12-10), 512 slots, rate → frames/s:
 *   25 → 39.05 (5 ticks; a 512-slot frame takes about 23 ms on the wire,
 *               so this is close to the DMX maximum; no transmit errors)
 *   30 or 33 → 32.56 (6 ticks; 30 is what Strand's own lxnetdmx uses)
 *   40 → 24.46 (8)   50 → 19.54 (10)   67 → 15.00 (13)
 *  100 → 9.78 (20; the value dmxtst uses)   200 → 4.88 (40)
 */
#define DMX_FRAME_PERIOD_MS  25

/*
 * Frame period in ms for a port's output rate setting (frames per second,
 * 0 = as fast as possible): the whole number of 5.12 ms driver ticks
 * nearest to 1/fps, at least 5 ticks, times 5 ms. Slower rates help some
 * older dimmers and fixtures. DMX512-A allows up to 1 s between frames, so
 * 1 frame/s (195 ticks, 998 ms) is the slowest.
 *
 * Rates the driver can produce (ticks → frames/s): 5 → 39.1, 6 → 32.6,
 * 7 → 27.9, 8 → 24.4, 10 → 19.5, 13 → 15.0, 20 → 9.8, 39 → 5.0, 195 → 1.0.
 */
#define DMX_TICK_US          5120
#define DMX_MIN_TICKS        5

static inline uint16_t dmx_period_ms(int fps)
{
    int ticks;

    if (fps <= 0)
        return DMX_FRAME_PERIOD_MS;
    /* round(1e6 / (fps * DMX_TICK_US)) */
    ticks = (2000000 / (fps * DMX_TICK_US) + 1) / 2;
    if (ticks < DMX_MIN_TICKS)
        ticks = DMX_MIN_TICKS;
    return (uint16_t)(ticks * 5);
}

/* FIONBIO for blocking control */
#define SN110_FIONBIO  0x5421

#endif /* SN110_DMX_IOCTL_H */
