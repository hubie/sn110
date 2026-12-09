/*
 * Art-Net 4 subscriber table. See artnet_subs.h.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#include "artnet_subs.h"

#include <string.h>

void artnet_subs_init(artnet_subs_t *t)
{
    memset(t, 0, sizeof(*t));
}

static int expired(const artnet_sub_t *s, uint32_t now_ms)
{
    return (now_ms - s->last_seen_ms) > ARTNET_SUB_TIMEOUT_MS;
}

void artnet_subs_update(artnet_subs_t *t, uint32_t source_ip,
                        const artnet_poll_reply_t *reply, uint32_t now_ms)
{
    artnet_sub_t *slot = NULL, *oldest = NULL;
    int i;

    /* One entry per (IP, BindIndex): multi-port devices send one reply per bind */
    for (i = 0; i < ARTNET_MAX_SUBS; i++) {
        artnet_sub_t *s = &t->sub[i];
        if (s->in_use && s->ip == source_ip && s->bind_index == reply->bind_index) {
            slot = s;
            break;
        }
    }
    if (!slot) {
        for (i = 0; i < ARTNET_MAX_SUBS; i++) {
            artnet_sub_t *s = &t->sub[i];
            if (!s->in_use || expired(s, now_ms)) {
                slot = s;
                break;
            }
            if (!oldest || (now_ms - s->last_seen_ms) > (now_ms - oldest->last_seen_ms))
                oldest = s;
        }
    }
    if (!slot)
        slot = oldest;                  /* table full: replace the stalest */

    if (reply->count == 0) {            /* not subscribed to anything */
        slot->in_use = 0;
        return;
    }
    slot->in_use = 1;
    slot->ip = source_ip;
    slot->bind_index = reply->bind_index;
    slot->last_seen_ms = now_ms;
    slot->count = reply->count;
    memcpy(slot->addrs, reply->addrs, sizeof(slot->addrs[0]) * reply->count);
}

int artnet_subs_lookup(artnet_subs_t *t, uint16_t port_address,
                       uint32_t *ips, int max, uint32_t now_ms)
{
    int i, j, k, n = 0;

    for (i = 0; i < ARTNET_MAX_SUBS && n < max; i++) {
        artnet_sub_t *s = &t->sub[i];
        int match = 0, dup = 0;

        if (!s->in_use)
            continue;
        if (expired(s, now_ms)) {
            s->in_use = 0;
            continue;
        }
        for (j = 0; j < s->count; j++)
            if (s->addrs[j] == port_address)
                match = 1;
        if (!match)
            continue;
        for (k = 0; k < n; k++)
            if (ips[k] == s->ip)
                dup = 1;               /* same device, several binds */
        if (!dup)
            ips[n++] = s->ip;
    }
    return n;
}
