/*
 * Art-Net 4 merging (per output port) and ArtSync handling.
 *
 * Merge rules (Art-Net 4 specification, "Data Merging"):
 *   - a source is an IP address + Physical port
 *   - at most two sources are merged (HTP); further sources are ignored
 *   - a silent source is held in the merge buffer for 10 s, then dropped
 *
 * Sync rules ("ArtSync"):
 *   - after an ArtSync the node buffers ArtDmx and outputs it on the next
 *     ArtSync; with no ArtSync for 4 s it returns to immediate output
 *   - an ArtSync is ignored if its IP differs from the latest ArtDmx, or
 *     while any port is merging
 *
 * Pure logic: no sockets, no clock reads (callers pass now_ms).
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef SN110_ARTNET_MERGE_H
#define SN110_ARTNET_MERGE_H

#include "../common.h"

#define ARTNET_MERGE_SOURCES 2

typedef struct {
    int      in_use;
    uint32_t ip;
    uint8_t  physical;
    uint8_t  last_sequence;
    uint32_t last_ms;
    uint16_t length;
    uint8_t  data[DMX_UNIVERSE_SIZE];
} artnet_source_t;

typedef struct {
    artnet_source_t src[ARTNET_MERGE_SOURCES];
    uint16_t length;                    /* merged length (max of sources) */
    uint8_t  data[DMX_UNIVERSE_SIZE];   /* merged (HTP) output */
} artnet_merge_t;

void artnet_merge_init(artnet_merge_t *m);

/*
 * Feed one ArtDmx frame. Returns 1 if it was accepted (merged output
 * updated), 0 if ignored (third source, or out of sequence).
 */
int artnet_merge_apply(artnet_merge_t *m, uint32_t ip, uint8_t physical,
                       uint8_t sequence, const uint8_t *data, uint16_t length,
                       uint32_t now_ms);

/* 1 if two sources have been heard within the merge timeout */
int artnet_merge_is_merging(const artnet_merge_t *m, uint32_t now_ms);

/* Sync state for the whole node */
typedef struct {
    int      active;          /* in synchronous mode */
    uint32_t last_sync_ms;
    uint32_t last_dmx_ip;     /* IP of the most recent ArtDmx */
} artnet_sync_t;

void artnet_sync_init(artnet_sync_t *s);

/* Record the sender of an accepted ArtDmx */
void artnet_sync_note_dmx(artnet_sync_t *s, uint32_t ip);

/*
 * An ArtSync arrived. Returns 1 if the caller should commit buffered
 * output now (sync accepted), 0 if it must be ignored.
 */
int artnet_sync_receive(artnet_sync_t *s, uint32_t ip, int any_port_merging,
                        uint32_t now_ms);

/*
 * Call every cycle. Returns 1 when sync mode just timed out (the caller
 * should commit any buffered output), 0 otherwise.
 */
int artnet_sync_tick(artnet_sync_t *s, uint32_t now_ms);

/* 1 if new ArtDmx data should be buffered until the next ArtSync */
int artnet_sync_buffering(const artnet_sync_t *s);

#endif /* SN110_ARTNET_MERGE_H */
