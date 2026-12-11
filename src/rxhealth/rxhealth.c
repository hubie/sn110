/*
 * rxhealth.c — notice when a DMX input gets frames back to back
 * (see rxhealth.h)
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#include "rxhealth.h"

#include <string.h>

void rxh_init(rxh_t *h)
{
    memset(h, 0, sizeof(*h));
}

static rxh_state_t judge(const rxh_sample_t *d)
{
    if (d->irq_dma >= RXH_MIN_DMA && d->irq >= (uint32_t)RXH_RATIO_LIMIT * d->irq_dma)
        return RXH_HALF;
    if (d->pkt == 0 && d->drp > 0)
        return RXH_NONE;
    return RXH_OK;
}

rxh_state_t rxh_update(rxh_t *h, const rxh_sample_t *s, uint32_t dt_ms)
{
    rxh_sample_t d;
    rxh_state_t now;

    if (!h->have_prev) {
        h->prev = *s;
        h->have_prev = 1;
        return h->state;
    }
    d.irq = s->irq - h->prev.irq;
    d.irq_dma = s->irq_dma - h->prev.irq_dma;
    d.pkt = (s->pkt - h->prev.pkt) & 0xFFFF;    /* /proc/dmx counters are 16 bits */
    d.drp = (s->drp - h->prev.drp) & 0xFFFF;
    h->prev = *s;
    h->fps_x10 = dt_ms ? (d.pkt * 10000u + dt_ms / 2) / dt_ms : 0;

    now = judge(&d);
    if (now != RXH_OK)
        h->warn_fps_x10 = h->fps_x10;
    if (now == h->cand) {
        if (h->run < RXH_LEAVE)
            h->run++;
    } else {
        h->cand = now;
        h->run = 1;
    }
    if (h->cand != RXH_OK && h->run >= RXH_ENTER)
        h->state = h->cand;
    else if (h->cand == RXH_OK && h->run >= RXH_LEAVE)
        h->state = RXH_OK;
    return h->state;
}

/* Number after the first ':' at or after p (skipping spaces) */
static int num_after_colon(const char *p, uint32_t *out)
{
    uint32_t v = 0;
    int digits = 0;

    p = strchr(p, ':');
    if (!p)
        return -1;
    p++;
    while (*p == ' ')
        p++;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (uint32_t)(*p - '0');
        p++;
        digits++;
    }
    if (!digits)
        return -1;
    *out = v;
    return 0;
}

/* Value in the line of /proc/interrupts that ends with exactly `name`:
 * "15:    4629 + dmx0rx" — the count is the number after "NN:". */
static int irq_count(const char *text, const char *name, uint32_t *out)
{
    const char *line = text;
    size_t n = strlen(name);

    while (line && *line) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        while (len && (line[len - 1] == ' ' || line[len - 1] == '\r'))
            len--;
        if (len > n && memcmp(line + len - n, name, n) == 0 &&
            (line[len - n - 1] == ' ' || line[len - n - 1] == '+'))
            return num_after_colon(line, out);
        line = end ? end + 1 : 0;
    }
    return -1;
}

int rxh_parse_interrupts(const char *text, int drv, uint32_t *irq, uint32_t *irq_dma)
{
    char name[16];

    memcpy(name, "dmx0rx", 7);
    name[3] = (char)('0' + drv);
    if (irq_count(text, name, irq) < 0)
        return -1;
    memcpy(name + 6, "dma", 4);
    return irq_count(text, name, irq_dma);
}

int rxh_parse_proc_dmx(const char *text, int drv, uint32_t *pkt, uint32_t *drp)
{
    char hdr[] = "DMX512: 0";
    const char *b, *next, *p;

    hdr[8] = (char)('0' + drv);
    b = strstr(text, hdr);
    if (!b)
        return -1;
    next = strstr(b + 1, "DMX512:");
    p = strstr(b, "RxPkt");
    if (!p || (next && p > next) || num_after_colon(p, pkt) < 0)
        return -1;
    p = strstr(b, "RxDrp");
    if (!p || (next && p > next) || num_after_colon(p, drp) < 0)
        return -1;
    return 0;
}

int rxh_parse_status_line(const char *line, int *port, rxh_state_t *state, char fps[8])
{
    int i = 0;

    if (strncmp(line, "port", 4) != 0 || (line[4] != '1' && line[4] != '2') ||
        strncmp(line + 5, "_rx=", 4) != 0)
        return -1;
    *port = line[4] - '0';
    if (strncmp(line + 9, "half ", 5) == 0)
        *state = RXH_HALF;
    else if (strncmp(line + 9, "none ", 5) == 0)
        *state = RXH_NONE;
    else
        return -1;
    line += 14;
    while (i < 7 && ((line[i] >= '0' && line[i] <= '9') || line[i] == '.')) {
        fps[i] = line[i];
        i++;
    }
    fps[i] = '\0';
    return i ? 0 : -1;
}
