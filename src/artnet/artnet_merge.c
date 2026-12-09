/*
 * Art-Net 4 merging (per output port) and ArtSync handling.
 * See artnet_merge.h for the rules implemented.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#include "artnet_merge.h"
#include "artnet.h"

#include <string.h>

/* A source silent this long may restart its sequence numbering */
#define SEQUENCE_RESET_MS 1000

void artnet_merge_init(artnet_merge_t *m)
{
    memset(m, 0, sizeof(*m));
}

static int source_alive(const artnet_source_t *s, uint32_t now_ms)
{
    return s->in_use && (now_ms - s->last_ms) <= ARTNET_MERGE_TIMEOUT_MS;
}

/* Accept unless the packet is older than the last one from this source.
 * Sequence 0 disables checking; 1..255 wraps (0 is skipped). */
static int sequence_ok(const artnet_source_t *s, uint8_t seq, uint32_t now_ms)
{
    uint8_t diff;

    if (seq == 0 || s->last_sequence == 0)
        return 1;
    if (now_ms - s->last_ms > SEQUENCE_RESET_MS)
        return 1;                       /* sender may have restarted */
    diff = (uint8_t)(seq - s->last_sequence);
    return diff < 128;                  /* same or newer (allowing wrap) */
}

static void recompute(artnet_merge_t *m, uint32_t now_ms)
{
    int i, ch;

    memset(m->data, 0, sizeof(m->data));
    m->length = 0;
    for (i = 0; i < ARTNET_MERGE_SOURCES; i++) {
        const artnet_source_t *s = &m->src[i];
        if (!source_alive(s, now_ms))
            continue;
        if (s->length > m->length)
            m->length = s->length;
        for (ch = 0; ch < s->length; ch++)
            if (s->data[ch] > m->data[ch])
                m->data[ch] = s->data[ch];        /* HTP */
    }
}

int artnet_merge_apply(artnet_merge_t *m, uint32_t ip, uint8_t physical,
                       uint8_t sequence, const uint8_t *data, uint16_t length,
                       uint32_t now_ms)
{
    artnet_source_t *slot = NULL;
    int i;

    if (length > DMX_UNIVERSE_SIZE)
        length = DMX_UNIVERSE_SIZE;

    /* Drop sources that have been silent past the merge timeout */
    for (i = 0; i < ARTNET_MERGE_SOURCES; i++)
        if (m->src[i].in_use && !source_alive(&m->src[i], now_ms))
            m->src[i].in_use = 0;

    /* Existing source? */
    for (i = 0; i < ARTNET_MERGE_SOURCES; i++) {
        if (m->src[i].in_use && m->src[i].ip == ip && m->src[i].physical == physical) {
            slot = &m->src[i];
            break;
        }
    }
    if (slot) {
        if (!sequence_ok(slot, sequence, now_ms))
            return 0;
    } else {
        for (i = 0; i < ARTNET_MERGE_SOURCES; i++) {
            if (!m->src[i].in_use) {
                slot = &m->src[i];
                memset(slot, 0, sizeof(*slot));
                slot->in_use = 1;
                slot->ip = ip;
                slot->physical = physical;
                break;
            }
        }
        if (!slot)
            return 0;                   /* third source: ignored */
    }

    slot->last_sequence = sequence;
    slot->last_ms = now_ms;
    slot->length = length;
    memcpy(slot->data, data, length);
    if (length < DMX_UNIVERSE_SIZE)
        memset(slot->data + length, 0, DMX_UNIVERSE_SIZE - length);

    recompute(m, now_ms);
    return 1;
}

int artnet_merge_is_merging(const artnet_merge_t *m, uint32_t now_ms)
{
    int i, n = 0;
    for (i = 0; i < ARTNET_MERGE_SOURCES; i++)
        if (source_alive(&m->src[i], now_ms))
            n++;
    return n >= 2;
}

void artnet_sync_init(artnet_sync_t *s)
{
    memset(s, 0, sizeof(*s));
}

void artnet_sync_note_dmx(artnet_sync_t *s, uint32_t ip)
{
    s->last_dmx_ip = ip;
}

int artnet_sync_receive(artnet_sync_t *s, uint32_t ip, int any_port_merging,
                        uint32_t now_ms)
{
    if (any_port_merging)
        return 0;
    if (s->last_dmx_ip != 0 && ip != s->last_dmx_ip)
        return 0;
    s->active = 1;
    s->last_sync_ms = now_ms;
    return 1;
}

int artnet_sync_tick(artnet_sync_t *s, uint32_t now_ms)
{
    if (s->active && (now_ms - s->last_sync_ms) >= ARTNET_SYNC_TIMEOUT_MS) {
        s->active = 0;
        return 1;
    }
    return 0;
}

int artnet_sync_buffering(const artnet_sync_t *s)
{
    return s->active;
}
