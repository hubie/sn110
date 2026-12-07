/*
 * Art-Net 4 protocol: packet parsing and building, plus the UDP socket.
 *
 * Clean-room implementation of the publicly available Art-Net 4
 * specification. Art-Net(TM) Designed by and Copyright Artistic Licence.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#include "artnet.h"
#include "../common.h"

#include <sys/types.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>

#ifdef HOST_BUILD
#define LOG(fmt, ...) fprintf(stderr, "artnet: " fmt "\n", ##__VA_ARGS__)
#else
#define LOG(fmt, ...) dprintf(2, "artnet: " fmt "\n", ##__VA_ARGS__)
#endif

/* Common header offsets */
#define OFF_OPCODE      8
#define OFF_PROTVER_LO  11

/* ArtDmx offsets */
#define DMX_SEQUENCE    12
#define DMX_PHYSICAL    13
#define DMX_SUBUNI      14
#define DMX_NET         15
#define DMX_LENGTH_HI   16
#define DMX_LENGTH_LO   17
#define DMX_DATA        18

/* ArtPoll offsets */
#define POLL_FLAGS      12
#define POLL_TOP_HI     14
#define POLL_TOP_LO     15
#define POLL_BOTTOM_HI  16
#define POLL_BOTTOM_LO  17

/* ArtPollReply offsets (Art-Net 4 field table) */
#define PR_IP           10
#define PR_PORT         14
#define PR_VERS_HI      16
#define PR_VERS_LO      17
#define PR_NET_SWITCH   18
#define PR_SUB_SWITCH   19
#define PR_OEM_HI       20
#define PR_OEM_LO       21
#define PR_STATUS1      23
#define PR_SHORT_NAME   26      /* 18 bytes */
#define PR_LONG_NAME    44      /* 64 bytes */
#define PR_NODE_REPORT  108     /* 64 bytes */
#define PR_NUM_PORTS_LO 173
#define PR_PORT_TYPES   174     /* [4] */
#define PR_GOOD_INPUT   178     /* [4] */
#define PR_GOOD_OUTPUT  182     /* [4] GoodOutputA */
#define PR_SW_IN        186     /* [4] */
#define PR_SW_OUT       190     /* [4] */
#define PR_STYLE        200
#define PR_MAC          201     /* 6 bytes */
#define PR_BIND_IP      207
#define PR_BIND_INDEX   211
#define PR_STATUS2      212
#define PR_GOOD_OUTPUT_B 213    /* [4] */

#define PORT_TYPE_OUTPUT  0x80  /* can output data from Art-Net */
#define PORT_TYPE_INPUT   0x40  /* can input onto Art-Net */
#define GOOD_DATA         0x80  /* GoodInput/GoodOutputA bit 7 */
#define GOOD_OUT_MERGING  0x08  /* GoodOutputA bit 3 */
#define STATUS1_INDICATORS_NORMAL 0xC0
#define STATUS1_PROG_NETWORK      0x20  /* Port-Address set by web browser */
#define STATUS2_WEB_CONFIG  0x01
#define STATUS2_DHCP_ACTIVE 0x02
#define STATUS2_DHCP_CAPABLE 0x04
#define STATUS2_15BIT       0x08
#define GOOD_OUT_B_CONTINUOUS 0x40
#define GOOD_OUT_B_RDM_OFF  0x80
#define STYLE_NODE          0x00

static uint16_t rd_le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static void wr_le16(uint8_t *p, uint16_t v) { p[0] = v & 0xFF; p[1] = v >> 8; }

static void put_header(uint8_t *buf, uint16_t opcode)
{
    memcpy(buf, ARTNET_MAGIC, ARTNET_MAGIC_LEN);
    wr_le16(buf + OFF_OPCODE, opcode);
}

static void put_ip(uint8_t *p, uint32_t ip)
{
    p[0] = (ip >> 24) & 0xFF;
    p[1] = (ip >> 16) & 0xFF;
    p[2] = (ip >> 8) & 0xFF;
    p[3] = ip & 0xFF;
}

/* Copy a C string into a fixed, null-terminated field */
static void put_str(uint8_t *dst, int field_len, const char *s)
{
    int n = s ? (int)strlen(s) : 0;
    if (n > field_len - 1)
        n = field_len - 1;
    memcpy(dst, s, n);
    dst[n] = 0;
}

/* ======================================================================== */
/* Parsing                                                                  */
/* ======================================================================== */

static artnet_msg_type_t parse_dmx(const uint8_t *buf, int len, artnet_dmx_t *d)
{
    uint16_t dmx_len;

    if (len < DMX_DATA + 1)
        return ARTNET_MSG_NONE;
    if (buf[OFF_PROTVER_LO] < ARTNET_PROTOCOL_VERSION && buf[OFF_PROTVER_LO - 1] == 0)
        return ARTNET_MSG_NONE;    /* pre-Art-Net-14 sender */

    dmx_len = (uint16_t)((buf[DMX_LENGTH_HI] << 8) | buf[DMX_LENGTH_LO]);
    if (dmx_len == 0)
        return ARTNET_MSG_NONE;
    if (dmx_len > DMX_UNIVERSE_SIZE)
        dmx_len = DMX_UNIVERSE_SIZE;
    if (DMX_DATA + dmx_len > len)
        dmx_len = (uint16_t)(len - DMX_DATA);   /* trust the datagram, not the header */

    d->sequence = buf[DMX_SEQUENCE];
    d->physical = buf[DMX_PHYSICAL];
    d->port_address = (uint16_t)(rd_le16(buf + DMX_SUBUNI) & 0x7FFF);
    d->length = dmx_len;
    d->data = buf + DMX_DATA;
    return ARTNET_MSG_DMX;
}

static artnet_msg_type_t parse_poll(const uint8_t *buf, int len, artnet_poll_t *p)
{
    if (len < ARTNET_POLL_MIN_LEN)
        return ARTNET_MSG_NONE;
    p->flags = buf[POLL_FLAGS];
    p->targeted = (p->flags & ARTNET_POLL_FLAG_TARGETED) && len >= POLL_BOTTOM_LO + 1;
    if (p->targeted) {
        p->target_top = (uint16_t)((buf[POLL_TOP_HI] << 8) | buf[POLL_TOP_LO]) & 0x7FFF;
        p->target_bottom = (uint16_t)((buf[POLL_BOTTOM_HI] << 8) | buf[POLL_BOTTOM_LO]) & 0x7FFF;
    } else {
        p->target_top = p->target_bottom = 0;
    }
    return ARTNET_MSG_POLL;
}

static artnet_msg_type_t parse_poll_reply(const uint8_t *buf, int len,
                                          artnet_poll_reply_t *r)
{
    int i;
    uint16_t base;

    if (len < ARTNET_POLL_REPLY_MIN_LEN)
        return ARTNET_MSG_NONE;

    r->ip = ((uint32_t)buf[PR_IP] << 24) | ((uint32_t)buf[PR_IP + 1] << 16) |
            ((uint32_t)buf[PR_IP + 2] << 8) | buf[PR_IP + 3];
    r->bind_index = len > PR_BIND_INDEX ? buf[PR_BIND_INDEX] : 0;
    r->count = 0;
    base = (uint16_t)(((buf[PR_NET_SWITCH] & 0x7F) << 8) | ((buf[PR_SUB_SWITCH] & 0x0F) << 4));

    /* Subscribed = any Port-Address listed in SwOut (output ports) or
     * SwIn (input ports) */
    for (i = 0; i < 4; i++) {
        uint8_t type = buf[PR_PORT_TYPES + i];
        if ((type & PORT_TYPE_OUTPUT) && r->count < ARTNET_REPLY_MAX_ADDRS)
            r->addrs[r->count++] = base | (buf[PR_SW_OUT + i] & 0x0F);
        if ((type & PORT_TYPE_INPUT) && r->count < ARTNET_REPLY_MAX_ADDRS)
            r->addrs[r->count++] = base | (buf[PR_SW_IN + i] & 0x0F);
    }
    return ARTNET_MSG_POLL_REPLY;
}

artnet_msg_type_t artnet_parse(const uint8_t *buf, int len, artnet_msg_t *msg)
{
    uint16_t opcode;

    msg->type = ARTNET_MSG_NONE;
    if (!buf || len < ARTNET_HEADER_LEN)
        return ARTNET_MSG_NONE;
    if (memcmp(buf, ARTNET_MAGIC, ARTNET_MAGIC_LEN) != 0)
        return ARTNET_MSG_NONE;

    opcode = rd_le16(buf + OFF_OPCODE);
    switch (opcode) {
    case ARTNET_OP_DMX:
        msg->type = parse_dmx(buf, len, &msg->u.dmx);
        break;
    case ARTNET_OP_POLL:
        msg->type = parse_poll(buf, len, &msg->u.poll);
        break;
    case ARTNET_OP_POLL_REPLY:
        msg->type = parse_poll_reply(buf, len, &msg->u.reply);
        break;
    case ARTNET_OP_SYNC:
        if (len >= ARTNET_SYNC_LEN - 2)    /* Aux1/Aux2 are optional to us */
            msg->type = ARTNET_MSG_SYNC;
        break;
    default:
        break;
    }
    return msg->type;
}

int artnet_poll_matches(const artnet_poll_t *poll, uint16_t port_address)
{
    if (!poll->targeted)
        return 1;
    return port_address >= poll->target_bottom && port_address <= poll->target_top;
}

/* ======================================================================== */
/* Building                                                                 */
/* ======================================================================== */

int artnet_build_poll_reply(uint8_t *buf, const artnet_node_info_t *node,
                            const artnet_port_info_t *port, int port_index)
{
    char report[64];
    uint8_t good = 0;

    memset(buf, 0, ARTNET_POLL_REPLY_LEN);
    put_header(buf, ARTNET_OP_POLL_REPLY);
    put_ip(buf + PR_IP, node->ip);
    wr_le16(buf + PR_PORT, ARTNET_PORT);
    buf[PR_VERS_HI] = (node->fw_version >> 8) & 0xFF;
    buf[PR_VERS_LO] = node->fw_version & 0xFF;
    buf[PR_NET_SWITCH] = ARTNET_PA_NET(port->port_address);
    buf[PR_SUB_SWITCH] = ARTNET_PA_SUB(port->port_address);
    buf[PR_OEM_HI] = (ARTNET_OEM_CODE >> 8) & 0xFF;
    buf[PR_OEM_LO] = ARTNET_OEM_CODE & 0xFF;
    buf[PR_STATUS1] = STATUS1_INDICATORS_NORMAL | STATUS1_PROG_NETWORK;
    put_str(buf + PR_SHORT_NAME, 18, node->short_name);
    put_str(buf + PR_LONG_NAME, 64, node->long_name);

    snprintf(report, sizeof(report), "#0001 [%04u] Power On Tests successful",
             (unsigned)(node->report_counter % 10000));
    put_str(buf + PR_NODE_REPORT, 64, report);

    /* One port per reply */
    if (port->mode == DMX_MODE_TX) {
        buf[PR_NUM_PORTS_LO] = 1;
        buf[PR_PORT_TYPES] = PORT_TYPE_OUTPUT;            /* DMX512 output */
        if (port->data_active)
            good |= GOOD_DATA;
        if (port->merging)
            good |= GOOD_OUT_MERGING;                     /* HTP: bit 1 clear */
        buf[PR_GOOD_OUTPUT] = good;
        buf[PR_SW_OUT] = ARTNET_PA_UNI(port->port_address);
        buf[PR_GOOD_OUTPUT_B] = GOOD_OUT_B_RDM_OFF | GOOD_OUT_B_CONTINUOUS;
    } else if (port->mode == DMX_MODE_RX) {
        buf[PR_NUM_PORTS_LO] = 1;
        buf[PR_PORT_TYPES] = PORT_TYPE_INPUT;             /* DMX512 input */
        buf[PR_GOOD_INPUT] = port->data_active ? GOOD_DATA : 0;
        buf[PR_SW_IN] = ARTNET_PA_UNI(port->port_address);
    }

    buf[PR_STYLE] = STYLE_NODE;
    memcpy(buf + PR_MAC, node->mac, 6);
    put_ip(buf + PR_BIND_IP, node->ip);
    buf[PR_BIND_INDEX] = (uint8_t)(port_index + 1);
    buf[PR_STATUS2] = STATUS2_WEB_CONFIG | STATUS2_DHCP_CAPABLE | STATUS2_15BIT |
                      (node->dhcp_configured ? STATUS2_DHCP_ACTIVE : 0);
    return ARTNET_POLL_REPLY_LEN;
}

int artnet_build_dmx(uint8_t *buf, uint8_t sequence, uint8_t physical,
                     uint16_t port_address, const uint8_t *data, int len)
{
    int wire_len;

    if (len < 0)
        len = 0;
    if (len > DMX_UNIVERSE_SIZE)
        len = DMX_UNIVERSE_SIZE;
    wire_len = (len + 1) & ~1;              /* even, per the specification */
    if (wire_len < 2)
        wire_len = 2;

    put_header(buf, ARTNET_OP_DMX);
    buf[10] = 0;
    buf[OFF_PROTVER_LO] = ARTNET_PROTOCOL_VERSION;
    buf[DMX_SEQUENCE] = sequence;
    buf[DMX_PHYSICAL] = physical;
    wr_le16(buf + DMX_SUBUNI, port_address & 0x7FFF);
    buf[DMX_LENGTH_HI] = (wire_len >> 8) & 0xFF;
    buf[DMX_LENGTH_LO] = wire_len & 0xFF;
    memset(buf + DMX_DATA, 0, wire_len);
    if (len > 0)
        memcpy(buf + DMX_DATA, data, len);
    return DMX_DATA + wire_len;
}

int artnet_build_poll(uint8_t *buf)
{
    memset(buf, 0, ARTNET_POLL_LEN);
    put_header(buf, ARTNET_OP_POLL);
    buf[OFF_PROTVER_LO] = ARTNET_PROTOCOL_VERSION;
    buf[20] = (ARTNET_OEM_CODE >> 8) & 0xFF;    /* OemHi */
    buf[21] = ARTNET_OEM_CODE & 0xFF;           /* OemLo */
    return ARTNET_POLL_LEN;
}

/* ======================================================================== */
/* Socket                                                                   */
/* ======================================================================== */

int artnet_init(void)
{
    int sock, one = 1;
    struct sockaddr_in addr;

    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0)
        return -1;

    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(ARTNET_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        LOG("bind failed: %d", errno);
        close(sock);
        return -1;
    }

    /* Non-blocking: select() is broken for UDP on Linux 2.0/uClinux.
     * 0x5421 is Linux's FIONBIO; host builds (macOS) use their own value. */
#ifdef HOST_BUILD
    ioctl(sock, FIONBIO, &one);
#else
    ioctl(sock, 0x5421, &one);
#endif

    LOG("listening on port %d", ARTNET_PORT);
    return sock;
}

int artnet_recv(int sock_fd, uint8_t *buf, int size, uint32_t *from_ip)
{
    struct sockaddr_in from;
    socklen_t fromlen = sizeof(from);
    int n = recvfrom(sock_fd, buf, size, 0, (struct sockaddr *)&from, &fromlen);

    if (n <= 0)
        return -1;
    if (from_ip)
        *from_ip = ntohl(from.sin_addr.s_addr);
    return n;
}

int artnet_send(int sock_fd, uint32_t ip, const uint8_t *buf, int len)
{
    struct sockaddr_in to;

    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(ARTNET_PORT);
    to.sin_addr.s_addr = htonl(ip);
    return sendto(sock_fd, buf, len, 0, (struct sockaddr *)&to, sizeof(to)) == len ? 0 : -1;
}

void artnet_cleanup(int sock_fd)
{
    if (sock_fd >= 0)
        close(sock_fd);
}
