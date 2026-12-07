/*
 * Art-Net 4 subscriber table.
 *
 * A node sending DMX input must unicast ArtDmx to each "subscriber" of the
 * universe: a device whose ArtPollReply lists the Port-Address in SwIn or
 * SwOut. Broadcast is not allowed (Art-Net 4, "Unicast Subscription"). The
 * node finds subscribers by polling; entries expire if they stop replying.
 *
 * Pure logic: callers pass now_ms.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef SN110_ARTNET_SUBS_H
#define SN110_ARTNET_SUBS_H

#include "artnet.h"

#define ARTNET_MAX_SUBS 16

typedef struct {
    int      in_use;
    uint32_t ip;
    uint8_t  bind_index;
    uint32_t last_seen_ms;
    int      count;
    uint16_t addrs[ARTNET_REPLY_MAX_ADDRS];
} artnet_sub_t;

typedef struct {
    artnet_sub_t sub[ARTNET_MAX_SUBS];
} artnet_subs_t;

void artnet_subs_init(artnet_subs_t *t);

/* Record an ArtPollReply received from source_ip (the UDP sender). */
void artnet_subs_update(artnet_subs_t *t, uint32_t source_ip,
                        const artnet_poll_reply_t *reply, uint32_t now_ms);

/*
 * Collect the distinct IPs subscribed to port_address (not expired) into
 * ips[0..max-1]. Returns the count.
 */
int artnet_subs_lookup(artnet_subs_t *t, uint16_t port_address,
                       uint32_t *ips, int max, uint32_t now_ms);

#endif /* SN110_ARTNET_SUBS_H */
