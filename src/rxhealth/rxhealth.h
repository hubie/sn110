/*
 * rxhealth.h — notice when a DMX input gets frames back to back
 *
 * A desk at its fastest DMX speed (ETC "Maximum") leaves almost no idle
 * line between frames. Strand's DMX driver needs that idle time to end a
 * frame (docs/solutions/runtime-errors/dmx-input-fast-desk.md):
 *
 *   - with the installer's driver fix (kernel_fix.fix_dmx_rx), the input
 *     gets about every other frame. The frames it skips arrive while the
 *     driver waits for the next break and are read by interrupt, so the
 *     port's receive interrupts far outnumber its receive-DMA interrupts
 *     (about 440 to 1, against 1 to 1 at a normal speed);
 *   - without it, the input gets no frames, and the driver drops an
 *     oversized "frame" about 2.4 times a second.
 *
 * The daemon reads the counters from /proc/interrupts and /proc/dmx once a
 * second and feeds them here. No I/O in this module, so it is tested on
 * the host.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef SN110_RXHEALTH_H
#define SN110_RXHEALTH_H

#include <stdint.h>

typedef enum {
    RXH_OK = 0,     /* nothing to report (also: no desk connected) */
    RXH_HALF,       /* frames back to back: about every other frame received */
    RXH_NONE        /* frames back to back: no frames received (driver not fixed) */
} rxh_state_t;

/* Counters as read (cumulative, as the kernel prints them) */
typedef struct {
    uint32_t irq;       /* the port's receive interrupts (/proc/interrupts dmxNrx) */
    uint32_t irq_dma;   /* its receive-DMA interrupts (dmxNrxdma) */
    uint32_t pkt;       /* RxPkt (/proc/dmx, 16 bits) */
    uint32_t drp;       /* RxDrp (/proc/dmx, 16 bits) */
} rxh_sample_t;

#define RXH_RATIO_LIMIT  20    /* receive interrupts per frame that mean "back to back" */
#define RXH_MIN_DMA       5    /* frames per sample needed to judge the ratio */
#define RXH_ENTER         3    /* bad samples in a row before the warning shows */
#define RXH_LEAVE        30    /* good samples in a row before it goes away */

typedef struct {
    int          have_prev;
    rxh_sample_t prev;
    rxh_state_t  state;     /* what to show */
    rxh_state_t  cand;      /* what the last samples point to */
    int          run;       /* samples in a row that agree with cand */
    uint32_t     fps_x10;   /* received frames per second x10 (last sample) */
    uint32_t     warn_fps_x10; /* the same, from the last sample that showed the
                                  problem: what the warning reports while it
                                  stays up after the input is fine again */
} rxh_t;

void        rxh_init(rxh_t *h);
/* dt_ms: time since the previous sample. Returns the state to show. */
rxh_state_t rxh_update(rxh_t *h, const rxh_sample_t *s, uint32_t dt_ms);

/*
 * Parsers for the kernel's text. drv is the driver's port number: "dmx<drv>rx"
 * in /proc/interrupts, "DMX512: <drv>" in /proc/dmx (/dev/dmx0 is driver
 * port 1, /dev/dmx1 is driver port 0). Return 0 on success, -1 if not found.
 */
int rxh_parse_interrupts(const char *text, int drv, uint32_t *irq, uint32_t *irq_dma);
int rxh_parse_proc_dmx(const char *text, int drv, uint32_t *pkt, uint32_t *drp);

/*
 * Parse one line of the daemon's status file (config.h STATUS_PATH):
 * "port<N>_rx=half 19.5" or "port<N>_rx=none 0". Sets *port (1 or 2),
 * *state and fps (up to 7 chars, digits and '.'). Returns 0, or -1.
 */
int rxh_parse_status_line(const char *line, int *port, rxh_state_t *state, char fps[8]);

#endif /* SN110_RXHEALTH_H */
