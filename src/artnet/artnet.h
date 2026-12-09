/*
 * Art-Net 4 protocol: packet parsing and building, plus the UDP socket.
 *
 * Packet layouts follow the Art-Net 4 specification (Artistic Licence,
 * document revision 1.4dp). The parse and build functions are pure (no
 * sockets, no globals) so they can be unit-tested on the host.
 *
 * Art-Net(TM) Designed by and Copyright Artistic Licence.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef SN110_ARTNET_H
#define SN110_ARTNET_H

#include "../common.h"

/* Art-Net constants */
#define ARTNET_PORT             6454    /* 0x1936 */
#define ARTNET_MAGIC            "Art-Net"
#define ARTNET_MAGIC_LEN        8       /* Including null terminator */
#define ARTNET_PROTOCOL_VERSION 14

/* OpCodes (transmitted low byte first) */
#define ARTNET_OP_POLL          0x2000
#define ARTNET_OP_POLL_REPLY    0x2100
#define ARTNET_OP_DMX           0x5000
#define ARTNET_OP_SYNC          0x5200

/*
 * OEM code reported in ArtPollReply. The specification requires a
 * registered code (free, https://art-net.org.uk/oem-code-zone/).
 * PLACEHOLDER until this firmware has one: replace with the registered code.
 */
#define ARTNET_OEM_CODE         0x00FF

/* Packet sizes */
#define ARTNET_HEADER_LEN       10      /* ID + OpCode */
#define ARTNET_DMX_HEADER_LEN   18
#define ARTNET_DMX_MAX_LEN      (ARTNET_DMX_HEADER_LEN + DMX_UNIVERSE_SIZE)
#define ARTNET_POLL_LEN         22      /* Art-Net 4 ArtPoll incl. Esta/Oem fields */
#define ARTNET_POLL_MIN_LEN     14      /* Older ArtPoll (no targeting) */
#define ARTNET_POLL_REPLY_LEN   239
#define ARTNET_POLL_REPLY_MIN_LEN 207   /* Consumers must accept >= 207 bytes */
#define ARTNET_SYNC_LEN         14

/* Timing (Art-Net 4 specification) */
#define ARTNET_MERGE_TIMEOUT_MS 10000   /* Failed merge source held this long */
#define ARTNET_SYNC_TIMEOUT_MS  4000    /* Leave sync mode without ArtSync */
#define ARTNET_KEEPALIVE_MS     900     /* Re-send unchanged input (800-1000) */
#define ARTNET_POLL_INTERVAL_MS 3000    /* Node polls to find subscribers */
#define ARTNET_SUB_TIMEOUT_MS   10000   /* Subscriber forgotten after this */

/* Port-Address: 15 bits = Net (7) | Sub-Net (4) | Universe (4) */
#define ARTNET_PORT_ADDRESS_MAX 32767
#define ARTNET_PA(net, sub, uni) \
    ((uint16_t)((((net) & 0x7F) << 8) | (((sub) & 0x0F) << 4) | ((uni) & 0x0F)))
#define ARTNET_PA_NET(pa)       (((pa) >> 8) & 0x7F)
#define ARTNET_PA_SUB(pa)       (((pa) >> 4) & 0x0F)
#define ARTNET_PA_UNI(pa)       ((pa) & 0x0F)

/* ArtPoll Flags */
#define ARTNET_POLL_FLAG_TARGETED 0x20  /* Bit 5: Targeted Mode */

/* Result of parsing one datagram */
typedef enum {
    ARTNET_MSG_NONE = 0,     /* not Art-Net, malformed, or unsupported OpCode */
    ARTNET_MSG_DMX,
    ARTNET_MSG_POLL,
    ARTNET_MSG_POLL_REPLY,
    ARTNET_MSG_SYNC
} artnet_msg_type_t;

typedef struct {
    uint8_t        sequence;      /* 0 = sequencing disabled */
    uint8_t        physical;
    uint16_t       port_address;  /* 15-bit */
    uint16_t       length;        /* 1-512 (clamped to the datagram) */
    const uint8_t *data;          /* points into the parsed buffer */
} artnet_dmx_t;

typedef struct {
    uint8_t  flags;
    int      targeted;            /* Flags bit 5 and target fields present */
    uint16_t target_top;          /* inclusive range of Port-Addresses */
    uint16_t target_bottom;
} artnet_poll_t;

/* Port-Addresses a device advertises in its ArtPollReply (SwIn/SwOut) */
#define ARTNET_REPLY_MAX_ADDRS 8
typedef struct {
    uint32_t ip;                  /* from the packet's IP field, host order */
    uint8_t  bind_index;
    int      count;
    uint16_t addrs[ARTNET_REPLY_MAX_ADDRS];
} artnet_poll_reply_t;

typedef struct {
    artnet_msg_type_t type;
    union {
        artnet_dmx_t        dmx;
        artnet_poll_t       poll;
        artnet_poll_reply_t reply;
    } u;
} artnet_msg_t;

/* Identity and per-port status used to build an ArtPollReply */
typedef struct {
    uint32_t ip;                  /* host byte order */
    uint8_t  mac[6];
    const char *short_name;       /* up to 17 chars */
    const char *long_name;        /* up to 63 chars */
    uint16_t fw_version;
    int      dhcp_configured;     /* Status2 bit 1 */
    uint16_t report_counter;      /* NodeReport [yyyy] counter, 0-9999 */
} artnet_node_info_t;

typedef struct {
    int      mode;                /* DMX_MODE_TX / DMX_MODE_RX / DMX_MODE_OFF */
    uint16_t port_address;
    int      data_active;         /* TX: output has live data; RX: input has data */
    int      merging;             /* TX: merging two sources */
} artnet_port_info_t;

/*
 * Parse one received datagram. Returns the message type (ARTNET_MSG_NONE
 * for anything to ignore). DMX data in *msg points into buf.
 */
artnet_msg_type_t artnet_parse(const uint8_t *buf, int len, artnet_msg_t *msg);

/*
 * Build an ArtPollReply describing one port (BindIndex = port + 1, one port
 * per reply so the ports may sit in different Net/Sub-Nets).
 * buf must hold ARTNET_POLL_REPLY_LEN bytes. Returns the length.
 */
int artnet_build_poll_reply(uint8_t *buf, const artnet_node_info_t *node,
                            const artnet_port_info_t *port, int port_index);

/* Build an ArtDmx packet. buf must hold ARTNET_DMX_MAX_LEN bytes.
 * Length is rounded up to an even number (2-512). Returns the length. */
int artnet_build_dmx(uint8_t *buf, uint8_t sequence, uint8_t physical,
                     uint16_t port_address, const uint8_t *data, int len);

/* Build an ArtPoll (no targeting). buf must hold ARTNET_POLL_LEN bytes. */
int artnet_build_poll(uint8_t *buf);

/* True if an ArtPoll should be answered for a port at port_address */
int artnet_poll_matches(const artnet_poll_t *poll, uint16_t port_address);

/*
 * Open the Art-Net UDP socket: bound to port 6454 on all interfaces,
 * broadcast enabled, non-blocking (select() is broken for UDP on this
 * kernel). Returns the fd, or -1.
 */
int artnet_init(void);

/* Non-blocking receive. Returns the datagram length (> 0) and the sender's
 * IP (host order), or -1 if nothing is waiting. */
int artnet_recv(int sock_fd, uint8_t *buf, int size, uint32_t *from_ip);

/* Send a datagram to ip:6454 (host-order IP). Returns 0 on success. */
int artnet_send(int sock_fd, uint32_t ip, const uint8_t *buf, int len);

void artnet_cleanup(int sock_fd);

#endif /* SN110_ARTNET_H */
