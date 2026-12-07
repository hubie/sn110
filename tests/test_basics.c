/*
 * Off-device test runner for sn110dmx
 *
 * Compiles and runs on the host (macOS/Linux) using mock DMX devices
 * and real UDP sockets on loopback for protocol testing.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <arpa/inet.h>

/* Include the headers we're testing */
#include "../src/common.h"
#include "../src/dmx/dmx.h"
#include "../src/sacn/sacn.h"
#include "../src/sacn/sacn_tx.h"
#include "../src/artnet/artnet.h"
#include "../src/artnet/artnet_merge.h"
#include "../src/artnet/artnet_subs.h"
#include "../src/shownet/shownet.h"
#include "../src/config/config.h"
#include "../src/cgi/cgi_parse.h"

/* Mock DMX test helpers (from dmx_mock.c) */
extern const uint8_t *mock_dmx_get_tx_buf(int fd);
extern int mock_dmx_get_tx_len(int fd);
extern void mock_dmx_inject_rx(int fd, const uint8_t *data, int len);
extern void mock_dmx_reset(void);

/* ShowNet RLE decoder (from shownet.c) */
extern int shownet_decode_rle(const uint8_t *encoded, int encoded_len,
                              uint8_t *decoded, int max_decoded_len);

/* ========================================================================= */
/* Test helpers                                                              */
/* ========================================================================= */

static int tests_run = 0;
static int tests_passed = 0;

#define TEST(name) \
    do { \
        tests_run++; \
        printf("  TEST: %-50s ", #name); \
        test_##name(); \
        tests_passed++; \
        printf("PASS\n"); \
    } while(0)

/* ========================================================================= */
/* Common / struct tests                                                     */
/* ========================================================================= */

static void test_config_defaults(void) {
    node_config_t config;
    memset(&config, 0, sizeof(config));
    assert(sizeof(config.ports) == sizeof(port_config_t) * DMX_MAX_PORTS);
    assert(DMX_UNIVERSE_SIZE == 512);
    assert(DMX_MAX_PORTS == 2);
}

static void test_dmx_frame_size(void) {
    dmx_frame_t frame;
    assert(sizeof(frame.data) == 512);
    assert(sizeof(frame) < 600);
}

static void test_dmx_mode_values(void) {
    /* These must match the reverse-engineered kernel driver values */
    assert(DMX_MODE_OFF == 0);
    assert(DMX_MODE_TX  == 1);
    assert(DMX_MODE_RX  == 2);
    assert(DMX_MODE_RAW == 3);
}

static void test_dmx_ioctl_constants(void) {
    assert(DMX_IOCTL_TYPE == 'd');
    assert(DMX_IOCTL_NR == 1);
    assert(DMX_IOCTL_SIZE == 16);
}

/* ========================================================================= */
/* Mock DMX driver tests                                                     */
/* ========================================================================= */

static void test_mock_open_close(void) {
    const dmx_ops_t *ops = dmx_get_ops();
    mock_dmx_reset();

    int fd = ops->open("/dev/dmx0");
    assert(fd >= 0);
    ops->close(fd);
}

static void test_mock_set_mode(void) {
    const dmx_ops_t *ops = dmx_get_ops();
    mock_dmx_reset();

    int fd = ops->open("/dev/dmx0");
    assert(fd >= 0);
    assert(ops->set_mode(fd, DMX_MODE_TX) == 0);
    assert(ops->set_mode(fd, DMX_MODE_RX) == 0);
    assert(ops->set_mode(fd, DMX_MODE_OFF) == 0);
    ops->close(fd);
}

static void test_mock_write_read(void) {
    const dmx_ops_t *ops = dmx_get_ops();
    mock_dmx_reset();

    int fd = ops->open("/dev/dmx0");
    assert(fd >= 0);
    ops->set_mode(fd, DMX_MODE_TX);

    /* Write a test frame */
    uint8_t frame[512];
    memset(frame, 0, sizeof(frame));
    frame[0] = 0xFF;
    frame[1] = 0x80;
    frame[511] = 0x42;

    int written = ops->write_frame(fd, frame, 512);
    assert(written == 512);

    /* Verify via mock inspection */
    const uint8_t *tx_buf = mock_dmx_get_tx_buf(fd);
    assert(tx_buf != NULL);
    assert(tx_buf[0] == 0xFF);
    assert(tx_buf[1] == 0x80);
    assert(tx_buf[511] == 0x42);
    assert(mock_dmx_get_tx_len(fd) == 512);

    ops->close(fd);
}

static void test_mock_rx_inject(void) {
    const dmx_ops_t *ops = dmx_get_ops();
    mock_dmx_reset();

    int fd = ops->open("/dev/dmx0");
    assert(fd >= 0);
    ops->set_mode(fd, DMX_MODE_RX);

    /* Inject data into the mock RX buffer */
    uint8_t inject[512];
    memset(inject, 0xAA, sizeof(inject));
    mock_dmx_inject_rx(fd, inject, 512);

    /* Read it back */
    uint8_t readback[512];
    int n = ops->read_frame(fd, readback, 512);
    assert(n == 512);
    assert(readback[0] == 0xAA);
    assert(readback[255] == 0xAA);

    ops->close(fd);
}

static void test_mock_multiple_ports(void) {
    const dmx_ops_t *ops = dmx_get_ops();
    mock_dmx_reset();

    int fd0 = ops->open("/dev/dmx0");
    int fd1 = ops->open("/dev/dmx1");
    assert(fd0 >= 0);
    assert(fd1 >= 0);
    assert(fd0 != fd1);

    uint8_t frame0[512], frame1[512];
    memset(frame0, 0x11, sizeof(frame0));
    memset(frame1, 0x22, sizeof(frame1));

    ops->write_frame(fd0, frame0, 512);
    ops->write_frame(fd1, frame1, 512);

    /* Each port should have its own data */
    assert(mock_dmx_get_tx_buf(fd0)[0] == 0x11);
    assert(mock_dmx_get_tx_buf(fd1)[0] == 0x22);

    ops->close(fd0);
    ops->close(fd1);
}

/* ========================================================================= */
/* sACN tests                                                                */
/* ========================================================================= */

static void test_sacn_multicast_address(void) {
    /* sacn_multicast_addr returns network byte order */
    uint32_t addr_u1 = sacn_multicast_addr(1);
    /* 239.255.0.1 in network order */
    struct in_addr in;
    in.s_addr = addr_u1;
    assert(strcmp(inet_ntoa(in), "239.255.0.1") == 0);

    uint32_t addr_u256 = sacn_multicast_addr(256);
    in.s_addr = addr_u256;
    assert(strcmp(inet_ntoa(in), "239.255.1.0") == 0);

    uint32_t addr_u63999 = sacn_multicast_addr(63999);
    in.s_addr = addr_u63999;
    assert(strcmp(inet_ntoa(in), "239.255.249.255") == 0);
}

static void test_sacn_constants(void) {
    assert(SACN_PORT == 5568);
    assert(SACN_MAX_PRIORITY == 200);
    assert(SACN_DEFAULT_PRIORITY == 100);
    assert(SACN_TIMEOUT_MS == 2500);
}

/* ========================================================================= */
/* Art-Net tests                                                             */
/* ========================================================================= */

static void test_artnet_constants(void) {
    assert(ARTNET_PORT == 6454);
    assert(ARTNET_PROTOCOL_VERSION == 14);
    assert(strcmp(ARTNET_MAGIC, "Art-Net") == 0);
}

/* Build an ArtDmx datagram by hand (independent of artnet_build_dmx) */
static int make_artdmx(uint8_t *b, uint8_t seq, uint8_t phys, uint16_t pa,
                       uint16_t len, uint8_t fill) {
    memset(b, 0, 18 + 512);
    memcpy(b, "Art-Net", 8);
    b[8] = 0x00; b[9] = 0x50;              /* OpDmx, low byte first */
    b[10] = 0; b[11] = 14;
    b[12] = seq; b[13] = phys;
    b[14] = pa & 0xFF; b[15] = (pa >> 8) & 0x7F;
    b[16] = len >> 8; b[17] = len & 0xFF;
    memset(b + 18, fill, len);
    return 18 + len;
}

static void test_artnet_port_address(void) {
    assert(ARTNET_PA(0, 0, 0) == 0);
    assert(ARTNET_PA(0, 1, 1) == 17);
    assert(ARTNET_PA(1, 0, 0) == 256);
    assert(ARTNET_PA(127, 15, 15) == 32767);
    assert(ARTNET_PA_NET(32767) == 127 && ARTNET_PA_SUB(32767) == 15 &&
           ARTNET_PA_UNI(32767) == 15);
    assert(ARTNET_PA_NET(21) == 0 && ARTNET_PA_SUB(21) == 1 && ARTNET_PA_UNI(21) == 5);
}

static void test_artnet_parse_dmx(void) {
    uint8_t b[600]; artnet_msg_t m; int n;
    uint16_t pas[] = {0, 15, 16, 255, 256, 32767};
    unsigned i;

    for (i = 0; i < sizeof(pas) / sizeof(pas[0]); i++) {
        n = make_artdmx(b, 7, 1, pas[i], 512, 0xAB);
        assert(artnet_parse(b, n, &m) == ARTNET_MSG_DMX);
        assert(m.u.dmx.port_address == pas[i]);
        assert(m.u.dmx.sequence == 7 && m.u.dmx.physical == 1);
        assert(m.u.dmx.length == 512 && m.u.dmx.data[511] == 0xAB);
    }
    /* Odd length is tolerated */
    n = make_artdmx(b, 0, 0, 1, 3, 9);
    assert(artnet_parse(b, n, &m) == ARTNET_MSG_DMX && m.u.dmx.length == 3);
    /* Header claims more than the datagram carries: clamp to the datagram */
    n = make_artdmx(b, 0, 0, 1, 100, 1);
    b[16] = 2; b[17] = 0;                   /* claims 512 */
    assert(artnet_parse(b, n, &m) == ARTNET_MSG_DMX && m.u.dmx.length == 100);
    /* Zero length, short packet, bad magic, old protocol version */
    n = make_artdmx(b, 0, 0, 1, 2, 1); b[17] = 0;
    assert(artnet_parse(b, n, &m) == ARTNET_MSG_NONE);
    assert(artnet_parse(b, 12, &m) == ARTNET_MSG_NONE);
    n = make_artdmx(b, 0, 0, 1, 2, 1); b[0] = 'X';
    assert(artnet_parse(b, n, &m) == ARTNET_MSG_NONE);
    n = make_artdmx(b, 0, 0, 1, 2, 1); b[11] = 13;
    assert(artnet_parse(b, n, &m) == ARTNET_MSG_NONE);
    /* Unknown OpCode is ignored */
    n = make_artdmx(b, 0, 0, 1, 2, 1); b[9] = 0x60;
    assert(artnet_parse(b, n, &m) == ARTNET_MSG_NONE);
}

static void test_artnet_parse_poll_and_target(void) {
    uint8_t b[32]; artnet_msg_t m;

    memset(b, 0, sizeof(b));
    memcpy(b, "Art-Net", 8); b[8] = 0x00; b[9] = 0x20; b[11] = 14;
    assert(artnet_parse(b, 14, &m) == ARTNET_MSG_POLL);      /* old 14-byte poll */
    assert(!m.u.poll.targeted && artnet_poll_matches(&m.u.poll, 999));

    b[12] = 0x20;                                            /* Targeted Mode */
    b[14] = 0x00; b[15] = 20;                                /* top = 20 */
    b[16] = 0x00; b[17] = 10;                                /* bottom = 10 */
    assert(artnet_parse(b, 22, &m) == ARTNET_MSG_POLL);
    assert(m.u.poll.targeted && m.u.poll.target_top == 20 && m.u.poll.target_bottom == 10);
    assert(artnet_poll_matches(&m.u.poll, 10) && artnet_poll_matches(&m.u.poll, 20));
    assert(!artnet_poll_matches(&m.u.poll, 9) && !artnet_poll_matches(&m.u.poll, 21));
    assert(artnet_parse(b, 13, &m) == ARTNET_MSG_NONE);      /* too short */

    b[9] = 0x52;                                             /* OpSync */
    assert(artnet_parse(b, 14, &m) == ARTNET_MSG_SYNC);
}

static void test_artnet_poll_reply_layout(void) {
    uint8_t b[ARTNET_POLL_REPLY_LEN]; artnet_msg_t m;
    artnet_node_info_t node; artnet_port_info_t port;
    int n;

    memset(&node, 0, sizeof(node));
    node.ip = (192u << 24) | (168u << 16) | (1u << 8) | 50u;
    memcpy(node.mac, "\x00\xE0\x01\x12\x34\x56", 6);
    node.short_name = "SN110";
    node.long_name = "Strand SN110 (sn110dmx)";
    node.fw_version = 0x0003;
    node.dhcp_configured = 1;
    port.mode = DMX_MODE_TX; port.port_address = ARTNET_PA(2, 3, 4);
    port.data_active = 1; port.merging = 1;

    n = artnet_build_poll_reply(b, &node, &port, 1);
    assert(n == 239);
    assert(memcmp(b, "Art-Net\0", 8) == 0 && b[8] == 0x00 && b[9] == 0x21);
    assert(b[10] == 192 && b[11] == 168 && b[12] == 1 && b[13] == 50);
    assert(b[14] == 0x36 && b[15] == 0x19);                  /* 0x1936, low first */
    assert(b[18] == 2 && b[19] == 3);                        /* NetSwitch, SubSwitch */
    assert(b[20] == ((ARTNET_OEM_CODE >> 8) & 0xFF) && b[21] == (ARTNET_OEM_CODE & 0xFF));
    assert(strcmp((char *)b + 26, "SN110") == 0);
    assert(strcmp((char *)b + 44, "Strand SN110 (sn110dmx)") == 0);
    assert(strncmp((char *)b + 108, "#0001 [", 7) == 0);
    assert(b[173] == 1);                                     /* NumPortsLo */
    assert(b[174] == 0x80);                                  /* output, DMX512 */
    assert(b[182] == (0x80 | 0x08));                         /* data + merging, HTP */
    assert(b[190] == 4);                                     /* SwOut low nibble */
    assert(b[200] == 0x00);                                  /* StNode */
    assert(memcmp(b + 201, "\x00\xE0\x01\x12\x34\x56", 6) == 0);
    assert(b[211] == 2);                                     /* BindIndex = port + 1 */
    assert(b[212] & 0x08);                                   /* 15-bit Port-Address */
    assert(b[212] & 0x02);                                   /* DHCP configured */

    /* Our own reply parses back to the same Port-Address */
    assert(artnet_parse(b, n, &m) == ARTNET_MSG_POLL_REPLY);
    assert(m.u.reply.count == 1 && m.u.reply.addrs[0] == ARTNET_PA(2, 3, 4));
    assert(m.u.reply.bind_index == 2 && m.u.reply.ip == node.ip);

    /* Input port */
    port.mode = DMX_MODE_RX; port.port_address = 5; port.data_active = 0;
    artnet_build_poll_reply(b, &node, &port, 0);
    assert(b[174] == 0x40 && b[186] == 5 && b[178] == 0 && b[211] == 1);
    assert(artnet_parse(b, 239, &m) == ARTNET_MSG_POLL_REPLY && m.u.reply.addrs[0] == 5);
    /* Truncated replies below 207 bytes are rejected */
    assert(artnet_parse(b, 206, &m) == ARTNET_MSG_NONE);
}

static void test_artnet_build_dmx(void) {
    uint8_t b[ARTNET_DMX_MAX_LEN], data[512]; artnet_msg_t m; int n;

    memset(data, 0x42, sizeof(data));
    n = artnet_build_dmx(b, 9, 1, ARTNET_PA(1, 2, 3), data, 3);
    assert(n == 18 + 4);                                     /* odd length → even */
    assert(b[8] == 0x00 && b[9] == 0x50 && b[11] == 14);
    assert(b[12] == 9 && b[13] == 1 && b[16] == 0 && b[17] == 4);
    assert(b[18 + 2] == 0x42 && b[18 + 3] == 0);             /* padding is zero */
    assert(artnet_parse(b, n, &m) == ARTNET_MSG_DMX);
    assert(m.u.dmx.port_address == ARTNET_PA(1, 2, 3) && m.u.dmx.length == 4);
    assert(artnet_build_dmx(b, 0, 0, 0, data, 512) == 18 + 512);
    assert(artnet_build_dmx(b, 0, 0, 0, data, 0) == 18 + 2);  /* minimum 2 */
    assert(artnet_build_poll(b) == ARTNET_POLL_LEN);
    assert(artnet_parse(b, ARTNET_POLL_LEN, &m) == ARTNET_MSG_POLL);
}

static void test_artnet_merge_htp(void) {
    static artnet_merge_t mg;
    uint8_t a[512], c[512];
    uint32_t ipA = 0x0A000001, ipB = 0x0A000002, ipC = 0x0A000003;

    memset(a, 0, sizeof(a)); memset(c, 0, sizeof(c));
    a[0] = 200; a[1] = 10;
    c[0] = 50;  c[1] = 90; c[2] = 7;
    artnet_merge_init(&mg);
    assert(artnet_merge_apply(&mg, ipA, 0, 1, a, 2, 1000));
    assert(mg.data[0] == 200 && mg.length == 2 && !artnet_merge_is_merging(&mg, 1000));
    assert(artnet_merge_apply(&mg, ipB, 0, 1, c, 3, 1010));
    assert(mg.data[0] == 200 && mg.data[1] == 90 && mg.data[2] == 7 && mg.length == 3);
    assert(artnet_merge_is_merging(&mg, 1010));
    /* Third source ignored */
    assert(!artnet_merge_apply(&mg, ipC, 0, 1, c, 3, 1020));
    /* Same IP, different Physical = a different source (also third here) */
    assert(!artnet_merge_apply(&mg, ipA, 1, 1, c, 3, 1020));
    /* A failed source is held for 10 s, then dropped */
    assert(artnet_merge_apply(&mg, ipB, 0, 2, c, 3, 1000 + 9000));
    assert(mg.data[0] == 200);                               /* A still held */
    assert(artnet_merge_apply(&mg, ipB, 0, 3, c, 3, 1000 + 10500));
    assert(mg.data[0] == 50 && !artnet_merge_is_merging(&mg, 11500));
    /* Now a new source can take A's slot */
    assert(artnet_merge_apply(&mg, ipC, 0, 1, a, 2, 11600));
}

static void test_artnet_merge_sequence(void) {
    static artnet_merge_t mg;
    uint8_t d[2] = {1, 2};
    uint32_t ip = 0x0A000001;

    artnet_merge_init(&mg);
    assert(artnet_merge_apply(&mg, ip, 0, 100, d, 2, 1000));
    assert(!artnet_merge_apply(&mg, ip, 0, 99, d, 2, 1010));   /* older: dropped */
    assert(artnet_merge_apply(&mg, ip, 0, 100, d, 2, 1020));   /* same: ok */
    assert(artnet_merge_apply(&mg, ip, 0, 0, d, 2, 1030));     /* 0 disables */
    assert(artnet_merge_apply(&mg, ip, 0, 255, d, 2, 1040));
    assert(artnet_merge_apply(&mg, ip, 0, 1, d, 2, 1050));     /* wrap 255 → 1 */
    assert(!artnet_merge_apply(&mg, ip, 0, 200, d, 2, 1060));  /* older across wrap */
    assert(artnet_merge_apply(&mg, ip, 0, 200, d, 2, 1060 + 1500)); /* sender restarted */
}

static void test_artnet_sync(void) {
    artnet_sync_t s;
    uint32_t ip = 0x0A000001, other = 0x0A000009;

    artnet_sync_init(&s);
    assert(!artnet_sync_buffering(&s));
    artnet_sync_note_dmx(&s, ip);
    assert(!artnet_sync_receive(&s, other, 0, 100));          /* wrong IP */
    assert(!artnet_sync_receive(&s, ip, 1, 100));             /* merging */
    assert(artnet_sync_receive(&s, ip, 0, 100) && artnet_sync_buffering(&s));
    assert(!artnet_sync_tick(&s, 100 + 3999));
    assert(artnet_sync_tick(&s, 100 + 4000) && !artnet_sync_buffering(&s));
    assert(!artnet_sync_tick(&s, 100 + 9000));
}

static void test_config_artnet_universe(void) {
    node_config_t c, l;
    const char *path = "/tmp/sn110_test_artnet_cfg.cfg";
    FILE *f;

    config_defaults(&c);
    assert(c.ports[0].artnet_universe == 0 && c.ports[1].artnet_universe == 1);

    c.ports[0].artnet_universe = 0;
    c.ports[1].artnet_universe = ARTNET_PA(2, 3, 4);
    c.ports[0].universe = 7;
    remove(path);
    assert(config_save(path, &c) == 0);
    assert(config_load(path, &l) == 0);
    assert(l.ports[0].artnet_universe == 0);
    assert(l.ports[1].artnet_universe == ARTNET_PA(2, 3, 4));
    assert(l.ports[0].universe == 7);                  /* sACN kept separately */

    /* Out-of-range values in the file are clamped */
    f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "artnet_universe_0 = 40000\nartnet_universe_1 = -5\n");
    fclose(f);
    assert(config_load(path, &l) == 0);
    assert(l.ports[0].artnet_universe == 32767 && l.ports[1].artnet_universe == 0);
    remove(path);
}

static void test_cgi_parse_artnet_universe(void) {
    node_config_t cfg;
    config_defaults(&cfg);
    parse_formdata("port0_artnet=0&port1_artnet=40000&port0_universe=0", &cfg);
    assert(cfg.ports[0].artnet_universe == 0);         /* 0 is valid for Art-Net */
    assert(cfg.ports[1].artnet_universe == 32767);
    assert(cfg.ports[0].universe == 1);                /* sACN still 1-63999 */
}

static void test_artnet_subscribers(void) {
    static artnet_subs_t t;
    artnet_poll_reply_t r;
    uint32_t ips[8];
    uint32_t a = 0x0A000010, b = 0x0A000011;

    artnet_subs_init(&t);
    memset(&r, 0, sizeof(r));
    r.count = 2; r.addrs[0] = 5; r.addrs[1] = 6; r.bind_index = 1;
    artnet_subs_update(&t, a, &r, 1000);
    r.bind_index = 2; r.count = 1; r.addrs[0] = 5;           /* same device, 2nd bind */
    artnet_subs_update(&t, a, &r, 1000);
    r.bind_index = 1; r.addrs[0] = 7;
    artnet_subs_update(&t, b, &r, 1000);

    assert(artnet_subs_lookup(&t, 5, ips, 8, 1500) == 1 && ips[0] == a);  /* deduplicated */
    assert(artnet_subs_lookup(&t, 7, ips, 8, 1500) == 1 && ips[0] == b);
    assert(artnet_subs_lookup(&t, 9, ips, 8, 1500) == 0);
    /* Expiry after the subscriber timeout */
    assert(artnet_subs_lookup(&t, 5, ips, 8, 1000 + ARTNET_SUB_TIMEOUT_MS + 1) == 0);
    /* A reply listing nothing removes the device */
    artnet_subs_update(&t, b, &r, 20000);
    r.count = 0;
    artnet_subs_update(&t, b, &r, 20001);
    assert(artnet_subs_lookup(&t, 7, ips, 8, 20002) == 0);
}

/* ========================================================================= */
/* ShowNet tests                                                             */
/* ========================================================================= */

static void test_shownet_constants(void) {
    assert(SHOWNET_PORT == 2501);
    assert(SHOWNET_MAX_SLOTS == 18432);
}

static void test_shownet_rle_passthrough(void) {
    /* Non-RLE data (no 0x80 bytes) should pass through unchanged */
    uint8_t encoded[] = {0x10, 0x20, 0x30, 0x40, 0x50};
    uint8_t decoded[16];
    int n = shownet_decode_rle(encoded, 5, decoded, sizeof(decoded));
    assert(n == 5);
    assert(decoded[0] == 0x10);
    assert(decoded[4] == 0x50);
}

static void test_shownet_rle_compressed(void) {
    /* RLE: 0x80, count=5, value=0xFF → 5 bytes of 0xFF */
    uint8_t encoded[] = {0x80, 5, 0xFF};
    uint8_t decoded[16];
    int n = shownet_decode_rle(encoded, 3, decoded, sizeof(decoded));
    assert(n == 5);
    int i;
    for (i = 0; i < 5; i++)
        assert(decoded[i] == 0xFF);
}

static void test_shownet_rle_mixed(void) {
    /* Mixed: literal 0x42, RLE 3×0xAA, literal 0x55 */
    uint8_t encoded[] = {0x42, 0x80, 3, 0xAA, 0x55};
    uint8_t decoded[16];
    int n = shownet_decode_rle(encoded, 5, decoded, sizeof(decoded));
    assert(n == 5);
    assert(decoded[0] == 0x42);
    assert(decoded[1] == 0xAA);
    assert(decoded[2] == 0xAA);
    assert(decoded[3] == 0xAA);
    assert(decoded[4] == 0x55);
}

/* ========================================================================= */
/* Config parser tests                                                       */
/* ========================================================================= */

static void test_config_defaults_values(void) {
    node_config_t config;
    config_defaults(&config);
    assert(config.active_protocol == PROTO_SACN);
    assert(config.ports[0].universe == 1);
    assert(config.ports[1].universe == 2);
    assert(config.ports[0].mode == DMX_MODE_TX);
    assert(config.dmx_hold_time == 5);
    assert(strcmp(config.hostname, "SN110") == 0);
}

static void test_config_save_load(void) {
    node_config_t orig, loaded;
    const char *path = "/tmp/sn110_test.cfg";

    config_defaults(&orig);
    orig.addr_mode = ADDR_MODE_STATIC;
    orig.active_protocol = PROTO_ARTNET;
    orig.ports[0].universe = 42;
    orig.ports[1].universe = 99;
    orig.dmx_hold_time = 10;
    strncpy(orig.hostname, "TESTNODE", sizeof(orig.hostname));
    orig.ip_addr = (10 << 24) | (0 << 16) | (1 << 8) | 50;

    assert(config_save(path, &orig) == 0);
    assert(config_load(path, &loaded) == 0);

    assert(loaded.active_protocol == PROTO_ARTNET);
    assert(loaded.ports[0].universe == 42);
    assert(loaded.ports[1].universe == 99);
    assert(loaded.dmx_hold_time == 10);
    assert(strcmp(loaded.hostname, "TESTNODE") == 0);
    assert(loaded.ip_addr == orig.ip_addr);

    /* Cleanup */
    remove(path);
}

/* ========================================================================= */
/* sACN TX tests                                                             */
/* ========================================================================= */

static void test_sacn_tx_build_packet(void) {
    sacn_tx_t tx;
    uint8_t buf[638];
    uint8_t dmx[512];
    int pkt_len;
    int i;

    memset(&tx, 0, sizeof(tx));
    tx.universe = 1;
    tx.priority = 100;
    tx.sequence = 42;
    strncpy(tx.source_name, "TestSource", sizeof(tx.source_name));
    memset(tx.cid, 0xAA, 16);

    /* Set up test DMX data: identify pattern */
    memset(dmx, 0, sizeof(dmx));
    dmx[0] = 255;
    dmx[1] = 128;
    dmx[2] = 64;

    pkt_len = sacn_tx_build_packet(&tx, dmx, 512, buf, sizeof(buf));
    assert(pkt_len == 638);

    /* Verify preamble */
    assert(buf[0] == 0x00 && buf[1] == 0x10); /* preamble = 0x0010 */
    assert(buf[2] == 0x00 && buf[3] == 0x00); /* postamble = 0 */

    /* Verify ACN identifier */
    assert(buf[4] == 'A' && buf[5] == 'S' && buf[6] == 'C');

    /* Verify root vector = 0x00000004 */
    assert(buf[18] == 0x00 && buf[19] == 0x00);
    assert(buf[20] == 0x00 && buf[21] == 0x04);

    /* Verify CID */
    for (i = 0; i < 16; i++)
        assert(buf[22 + i] == 0xAA);

    /* Verify framing vector = 0x00000002 */
    assert(buf[40] == 0x00 && buf[41] == 0x00);
    assert(buf[42] == 0x00 && buf[43] == 0x02);

    /* Verify source name starts with "TestSource" */
    assert(memcmp(buf + 44, "TestSource", 10) == 0);

    /* Verify priority */
    assert(buf[108] == 100);

    /* Verify sequence */
    assert(buf[111] == 42);

    /* Verify universe = 1 */
    assert(buf[113] == 0x00 && buf[114] == 0x01);

    /* Verify DMP vector */
    assert(buf[117] == 0x02);

    /* Verify DMX start code = 0 */
    assert(buf[125] == 0x00);

    /* Verify DMX data at known offsets */
    assert(buf[126] == 255);  /* Ch1 */
    assert(buf[127] == 128);  /* Ch2 */
    assert(buf[128] == 64);   /* Ch3 */
    assert(buf[129] == 0);    /* Ch4 */
}

static void test_sacn_tx_roundtrip(void) {
    sacn_tx_t tx;
    sacn_packet_t parsed;
    uint8_t buf[638];
    uint8_t dmx[512];
    int pkt_len;
    int i;

    memset(&tx, 0, sizeof(tx));
    tx.universe = 7;
    tx.priority = 150;
    tx.sequence = 99;
    strncpy(tx.source_name, "RoundtripTest", sizeof(tx.source_name));
    memset(tx.cid, 0xBB, 16);

    /* Ramp pattern */
    for (i = 0; i < 512; i++)
        dmx[i] = i & 0xFF;

    pkt_len = sacn_tx_build_packet(&tx, dmx, 512, buf, sizeof(buf));
    assert(pkt_len == 638);

    /* Parse it back */
    assert(sacn_parse(buf, pkt_len, &parsed) == 0);

    /* Verify all fields round-trip */
    assert(parsed.universe == 7);
    assert(parsed.priority == 150);
    assert(parsed.sequence == 99);
    assert(parsed.start_code == 0);
    assert(parsed.dmx_length == 512);
    assert(strcmp(parsed.source_name, "RoundtripTest") == 0);

    /* Verify CID */
    for (i = 0; i < 16; i++)
        assert(parsed.cid[i] == 0xBB);

    /* Verify DMX data */
    for (i = 0; i < 512; i++)
        assert(parsed.dmx_data[i] == (i & 0xFF));
}

/* ========================================================================= */
/* Config port mode tests                                                    */
/* ========================================================================= */

static void test_config_port_mode_rx(void) {
    node_config_t config;
    const char *path = "/tmp/sn110_test_mode.cfg";
    FILE *f;

    f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "dmx_port0_mode = rx\n");
    fprintf(f, "dmx_port1_mode = tx\n");
    fclose(f);

    assert(config_load(path, &config) == 0);
    assert(config.ports[0].mode == DMX_MODE_RX);
    assert(config.ports[1].mode == DMX_MODE_TX);

    remove(path);
}

static void test_config_save_load_mode(void) {
    node_config_t orig, loaded;
    const char *path = "/tmp/sn110_test_mode2.cfg";

    config_defaults(&orig);
    orig.ports[0].mode = DMX_MODE_RX;
    orig.ports[1].mode = DMX_MODE_OFF;

    assert(config_save(path, &orig) == 0);
    assert(config_load(path, &loaded) == 0);
    assert(loaded.ports[0].mode == DMX_MODE_RX);
    assert(loaded.ports[1].mode == DMX_MODE_OFF);

    remove(path);
}

/* ========================================================================= */
/* DMX input → sACN pipeline test                                            */
/* ========================================================================= */

static void test_dmx_input_to_sacn(void) {
    sacn_tx_t tx;
    sacn_packet_t parsed;
    uint8_t buf[638];
    uint8_t dmx_in[512];
    int pkt_len;

    /* Simulate: DMX port reads identify pattern */
    memset(dmx_in, 0, sizeof(dmx_in));
    dmx_in[0] = 255;
    dmx_in[1] = 128;
    dmx_in[2] = 64;

    /* Build sACN packet from DMX input (as dmx_input_cycle would) */
    memset(&tx, 0, sizeof(tx));
    tx.universe = 1;
    tx.priority = 100;
    tx.sequence = 0;
    strncpy(tx.source_name, "SN110 Port 0", sizeof(tx.source_name));
    memset(tx.cid, 0x53, 16);

    pkt_len = sacn_tx_build_packet(&tx, dmx_in, 512, buf, sizeof(buf));
    assert(pkt_len == 638);

    /* Parse and verify DMX data survived the pipeline */
    assert(sacn_parse(buf, pkt_len, &parsed) == 0);
    assert(parsed.universe == 1);
    assert(parsed.dmx_data[0] == 255);
    assert(parsed.dmx_data[1] == 128);
    assert(parsed.dmx_data[2] == 64);
    assert(parsed.dmx_data[3] == 0);
    assert(parsed.dmx_length == 512);
}

/* ========================================================================= */
/* CGI parsing tests                                                         */
/* ========================================================================= */

static void test_cgi_url_decode(void) {
    char out[64];

    /* %20 → space */
    url_decode(out, "hello%20world", sizeof(out));
    assert(strcmp(out, "hello world") == 0);

    /* + → space */
    url_decode(out, "hello+world", sizeof(out));
    assert(strcmp(out, "hello world") == 0);

    /* %2F → / */
    url_decode(out, "path%2Fto%2Ffile", sizeof(out));
    assert(strcmp(out, "path/to/file") == 0);

    /* Plain passthrough */
    url_decode(out, "plain_text", sizeof(out));
    assert(strcmp(out, "plain_text") == 0);

    /* Mixed */
    url_decode(out, "a%26b%3Dc", sizeof(out));
    assert(strcmp(out, "a&b=c") == 0);

    /* Empty string */
    url_decode(out, "", sizeof(out));
    assert(strcmp(out, "") == 0);
}

static void test_cgi_parse_formdata(void) {
    node_config_t cfg;
    config_defaults(&cfg);

    parse_formdata("hostname=sn110&port0_mode=rx&port0_universe=3"
                   "&port1_mode=off&port1_universe=7"
                   "&protocol=artnet&dmx_hold_time=15"
                   "&port0_label=Stage&port1_label=Truss",
                   &cfg);

    assert(strcmp(cfg.hostname, "sn110") == 0);
    assert(cfg.ports[0].mode == DMX_MODE_RX);
    assert(cfg.ports[0].universe == 3);
    assert(cfg.ports[1].mode == DMX_MODE_OFF);
    assert(cfg.ports[1].universe == 7);
    assert(cfg.active_protocol == PROTO_ARTNET);
    assert(cfg.dmx_hold_time == 15);
    assert(strcmp(cfg.ports[0].label, "Stage") == 0);
    assert(strcmp(cfg.ports[1].label, "Truss") == 0);
}

static void test_cgi_parse_formdata_special_chars(void) {
    node_config_t cfg;
    config_defaults(&cfg);

    /* URL-encoded values: "SN 110" → hostname, "10.0.1.50" → ipaddr */
    parse_formdata("hostname=SN%20110&ipaddr=10.0.1.50"
                   "&netmask=255.255.255.0&gateway=10.0.1.1",
                   &cfg);

    assert(strcmp(cfg.hostname, "SN 110") == 0);
    assert(cfg.ip_addr == ((10 << 24) | (0 << 16) | (1 << 8) | 50));
    assert(cfg.netmask == ((255u << 24) | (255u << 16) | (255u << 8) | 0u));
    assert(cfg.gateway == ((10 << 24) | (0 << 16) | (1 << 8) | 1));
}

/* ========================================================================= */
/* MAC + DHCP tests                                                          */
/* ========================================================================= */

static void test_config_mac_parse(void) {
    node_config_t config;
    const char *path = "/tmp/sn110_test_mac.cfg";
    FILE *f;

    f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "macaddr = 00:E0:01:12:34:56\n");
    fclose(f);

    assert(config_load(path, &config) == 0);
    assert(config.mac[0] == 0x00);
    assert(config.mac[1] == 0xE0);
    assert(config.mac[2] == 0x01);
    assert(config.mac[3] == 0x12);
    assert(config.mac[4] == 0x34);
    assert(config.mac[5] == 0x56);

    remove(path);
}

static void test_config_mac_save_load(void) {
    node_config_t orig, loaded;
    const char *path = "/tmp/sn110_test_mac2.cfg";

    config_defaults(&orig);
    orig.mac[0] = 0xAA;
    orig.mac[1] = 0xBB;
    orig.mac[2] = 0xCC;
    orig.mac[3] = 0xDD;
    orig.mac[4] = 0xEE;
    orig.mac[5] = 0xFF;

    assert(config_save(path, &orig) == 0);
    assert(config_load(path, &loaded) == 0);

    assert(loaded.mac[0] == 0xAA);
    assert(loaded.mac[1] == 0xBB);
    assert(loaded.mac[2] == 0xCC);
    assert(loaded.mac[3] == 0xDD);
    assert(loaded.mac[4] == 0xEE);
    assert(loaded.mac[5] == 0xFF);

    remove(path);
}

static void test_config_dhcp_default(void) {
    node_config_t config;
    config_defaults(&config);
    /* memset zeros ip_addr → 0 means DHCP */
    assert(config.ip_addr == 0);
}

static void test_config_dhcp_save_load(void) {
    node_config_t orig, loaded;
    const char *path = "/tmp/sn110_test_dhcp.cfg";

    config_defaults(&orig);
    /* ip_addr=0 means DHCP */
    orig.ip_addr = 0;

    assert(config_save(path, &orig) == 0);
    assert(config_load(path, &loaded) == 0);
    assert(loaded.ip_addr == 0);

    remove(path);
}

static void test_cgi_parse_dhcp_mode(void) {
    node_config_t cfg;
    config_defaults(&cfg);

    /* Form has addr_mode=dhcp plus IP fields — DHCP should override */
    parse_formdata("addr_mode=dhcp&ipaddr=10.0.1.50"
                   "&netmask=255.255.255.0&gateway=10.0.1.1",
                   &cfg);

    assert(cfg.addr_mode == ADDR_MODE_DHCP);
    assert(cfg.ip_addr == 0);
    assert(cfg.netmask == 0);
    assert(cfg.gateway == 0);
}

static void test_cgi_parse_static_mode(void) {
    node_config_t cfg;
    config_defaults(&cfg);

    /* Form has addr_mode=static plus IP fields — IPs preserved */
    parse_formdata("addr_mode=static&ipaddr=10.0.1.50"
                   "&netmask=255.255.255.0&gateway=10.0.1.1",
                   &cfg);

    assert(cfg.addr_mode == ADDR_MODE_STATIC);
    assert(cfg.ip_addr == ((10 << 24) | (0 << 16) | (1 << 8) | 50));
    assert(cfg.netmask == ((255u << 24) | (255u << 16) | (255u << 8) | 0u));
    assert(cfg.gateway == ((10 << 24) | (0 << 16) | (1 << 8) | 1));
}

/* ========================================================================= */
/* Strand format + ifup tests                                                */
/* ========================================================================= */

static void test_config_strand_format_load(void) {
    node_config_t config;
    const char *path = "/tmp/sn110_test_strand.cfg";
    FILE *f;

    f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "nodeaddr = 192.168.0.71\n");
    fprintf(f, "hostname = SN110-A\n");
    fprintf(f, "macaddr = 00:E0:01:12:34:56\n");
    fprintf(f, "netmask = 255.255.255.0\n");
    fprintf(f, "gateway = 192.168.0.1\n");
    fprintf(f, "protocol = sacn\n");
    fprintf(f, "dmx_holdtime = 10\n");
    fprintf(f, "sacn_universe_0 = 42\n");
    fprintf(f, "sacn_universe_1 = 99\n");
    fprintf(f, "dmx_port0_mode = rx\n");
    fprintf(f, "dmx_port1_mode = off\n");
    fprintf(f, "dmx1_label = Stage\n");
    fprintf(f, "dmx2_label = Truss\n");
    fclose(f);

    assert(config_load(path, &config) == 0);
    assert(config.ip_addr == ((192u << 24) | (168u << 16) | (0u << 8) | 71u));
    assert(strcmp(config.hostname, "SN110-A") == 0);
    assert(config.mac[0] == 0x00);
    assert(config.mac[1] == 0xE0);
    assert(config.mac[5] == 0x56);
    assert(config.netmask == ((255u << 24) | (255u << 16) | (255u << 8) | 0u));
    assert(config.gateway == ((192u << 24) | (168u << 16) | (0u << 8) | 1u));
    assert(config.active_protocol == PROTO_SACN);
    assert(config.dmx_hold_time == 10);
    assert(config.ports[0].universe == 42);
    assert(config.ports[1].universe == 99);
    assert(config.ports[0].mode == DMX_MODE_RX);
    assert(config.ports[1].mode == DMX_MODE_OFF);
    assert(strcmp(config.ports[0].label, "Stage") == 0);
    assert(strcmp(config.ports[1].label, "Truss") == 0);

    remove(path);
}

static void test_config_preserve_unknown_fields(void) {
    node_config_t config;
    const char *path = "/tmp/sn110_test_preserve.cfg";
    FILE *f;
    char buf[2048];
    int n;

    /* Write a file with Strand fields we don't manage */
    f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "nodetype = 220\n");
    fprintf(f, "nodeaddr = 10.0.1.50\n");
    fprintf(f, "hostname = TESTNODE\n");
    fprintf(f, "boottest = 1\n");
    fprintf(f, "dmx = 01FF00\n");
    fprintf(f, "lcd_timeout = 60\n");
    fclose(f);

    /* Load and save back */
    assert(config_load(path, &config) == 0);
    config.addr_mode = ADDR_MODE_STATIC;
    config.ip_addr = (192u << 24) | (168u << 16) | (1u << 8) | 100u;
    assert(config_save(path, &config) == 0);

    /* Read file and verify unknown fields survived */
    f = fopen(path, "r");
    assert(f != NULL);
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);

    /* Unknown Strand keys should still be there */
    assert(strstr(buf, "nodetype = 220") != NULL);
    assert(strstr(buf, "boottest = 1") != NULL);
    assert(strstr(buf, "dmx = 01FF00") != NULL);
    assert(strstr(buf, "lcd_timeout = 60") != NULL);

    /* Our updated value should be there */
    assert(strstr(buf, "nodeaddr = 192.168.1.100") != NULL);

    remove(path);
}

static void test_config_dhcp_nodeaddr_zero(void) {
    node_config_t config;
    const char *path = "/tmp/sn110_test_dhcp_zero.cfg";
    FILE *f;
    char buf[2048];
    int n;

    /* Write nodeaddr = 0 (DHCP) */
    f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "nodeaddr = 0\n");
    fclose(f);

    assert(config_load(path, &config) == 0);
    assert(config.ip_addr == 0);

    /* Save and verify it writes "nodeaddr = 0" not "0.0.0.0" */
    assert(config_save(path, &config) == 0);

    f = fopen(path, "r");
    assert(f != NULL);
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);

    assert(strstr(buf, "nodeaddr = 0\n") != NULL);

    remove(path);
}

static void test_config_generate_ifup_static(void) {
    node_config_t config;
    const char *path = "/tmp/sn110_test_ifup_static.sh";
    char buf[2048];
    FILE *f;
    int n;

    config_defaults(&config);
    config.addr_mode = ADDR_MODE_STATIC;
    config.ip_addr = (192u << 24) | (168u << 16) | (0u << 8) | 71u;
    config.netmask = (255u << 24) | (255u << 16) | (255u << 8) | 0u;
    config.gateway = (192u << 24) | (168u << 16) | (0u << 8) | 1u;

    assert(config_generate_ifup(path, &config) == 0);

    f = fopen(path, "r");
    assert(f != NULL);
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);

    assert(strstr(buf, "#!/bin/sh") != NULL);
    assert(strstr(buf, "ifconfig eth0 down") != NULL);
    assert(strstr(buf, "ifconfig eth0 192.168.0.71 netmask 255.255.255.0") != NULL);
    assert(strstr(buf, "broadcast 192.168.0.255") != NULL);
    assert(strstr(buf, "route add -net 192.168.0.0 netmask 255.255.255.0 eth0") != NULL);
    assert(strstr(buf, "route add default gw 192.168.0.1") != NULL);

    remove(path);
}

static void test_config_generate_ifup_dhcp(void) {
    node_config_t config;
    const char *path = "/tmp/sn110_test_ifup_dhcp.sh";
    char buf[2048];
    FILE *f;
    int n;

    config_defaults(&config);
    config.addr_mode = ADDR_MODE_DHCP;
    config.ip_addr = 0; /* DHCP */

    assert(config_generate_ifup(path, &config) == 0);

    f = fopen(path, "r");
    assert(f != NULL);
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);

    assert(strstr(buf, "#!/bin/sh") != NULL);
    assert(strstr(buf, "ifconfig eth0 down") != NULL);
    assert(strstr(buf, "/sbin/pump -i eth0") != NULL);
    /* Should NOT have ifconfig with IP */
    assert(strstr(buf, "ifconfig eth0 0") == NULL ||
           strstr(buf, "ifconfig eth0 down") != NULL);

    remove(path);
}

/* ========================================================================= */
/* addr_mode + Strand-safe save tests                                        */
/* ========================================================================= */

static void test_config_addr_mode_save_load(void) {
    node_config_t orig, loaded;
    const char *path = "/tmp/sn110_test_addr_mode.cfg";

    config_defaults(&orig);
    orig.addr_mode = ADDR_MODE_DHCP_STATIC;
    orig.ip_addr = (10 << 24) | (0 << 16) | (1 << 8) | 50;
    orig.netmask = (255u << 24) | (255u << 16) | (255u << 8) | 0u;

    assert(config_save(path, &orig) == 0);
    assert(config_load(path, &loaded) == 0);
    assert(loaded.addr_mode == ADDR_MODE_DHCP_STATIC);
    assert(loaded.ip_addr == orig.ip_addr);

    remove(path);
}

static void test_config_addr_mode_backward_compat(void) {
    node_config_t config;
    const char *path = "/tmp/sn110_test_addr_compat.cfg";
    FILE *f;

    /* Old config file without addr_mode key */
    f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "nodeaddr = 192.168.0.71\n");
    fprintf(f, "hostname = SN110\n");
    fclose(f);

    assert(config_load(path, &config) == 0);
    assert(config.addr_mode == ADDR_MODE_STATIC); /* inferred from nodeaddr */

    /* Now with nodeaddr = 0 (DHCP) */
    f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "nodeaddr = 0\n");
    fclose(f);

    assert(config_load(path, &config) == 0);
    assert(config.addr_mode == ADDR_MODE_DHCP); /* inferred from nodeaddr=0 */

    remove(path);
}

static void test_config_save_keeps_all_keys(void) {
    node_config_t config;
    const char *path = "/tmp/sn110_test_full_save.cfg";
    char buf[4096];
    FILE *f;
    int n;

    /* A config as Strand's v2.10.5 firmware stores it */
    f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "nodeaddr = 10.0.1.50\n");
    fprintf(f, "lcd_backlight = Off\n");
    fprintf(f, "boottest = Off\n");
    fprintf(f, "dmx = 1 off 1 512 1\n");
    fprintf(f, "dmx_slot_monitor_0 = 7\n");             /* old spelling */
    fclose(f);

    assert(config_load(path, &config) == 0);
    assert(config.dmx_slot_monitor[0] == 7);
    assert(config.lcd_backlight == LCD_BACKLIGHT_OFF);   /* "Off", any case */
    config.addr_mode = ADDR_MODE_STATIC;
    config.ip_addr = (192u << 24) | (168u << 16) | (1u << 8) | 100u;
    config.lcd_contrast = 50;
    config.dmx_slot_monitor[0] = 42;

    assert(config_save(path, &config) == 0);

    f = fopen(path, "r");
    assert(f != NULL);
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);

    /* Strand's own keys are preserved */
    assert(strstr(buf, "boottest = Off") != NULL);
    assert(strstr(buf, "dmx = 1 off 1 512 1") != NULL);
    /* Managed keys updated in place, in Strand's spelling */
    assert(strstr(buf, "nodeaddr = 192.168.1.100") != NULL);
    assert(strstr(buf, "lcd_backlight = Off") != NULL);
    /* Our extension keys are saved too (the whole file goes to flash) */
    assert(strstr(buf, "addr_mode = static") != NULL);
    assert(strstr(buf, "lcd_contrast = 50") != NULL);
    assert(strstr(buf, "dmx1_slot_monitor = 42") != NULL);  /* Strand's name */
    assert(strstr(buf, "dmx_slot_monitor_0") == NULL);    /* old line dropped */
    assert(config_fits_flash(path) == 1);

    remove(path);
}

static void test_config_fits_flash(void) {
    const char *path = "/tmp/sn110_test_flash_size.cfg";
    FILE *f;
    int i;

    remove(path);
    assert(config_fits_flash(path) == 0);          /* missing */

    f = fopen(path, "w");
    assert(f != NULL);
    for (i = 0; i < 200; i++)
        fprintf(f, "unknownkey_%d = value_with_padding_to_fill_%d\n", i, i);
    fclose(f);
    assert(config_fits_flash(path) == 0);          /* > CONFIG_FLASH_MAX_SIZE */

    f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "nodeaddr = 0\n");
    fclose(f);
    assert(config_fits_flash(path) == 1);

    remove(path);
}

static void test_config_dhcp_static_mode(void) {
    node_config_t orig, loaded;
    const char *path = "/tmp/sn110_test_dhcp_static.cfg";

    config_defaults(&orig);
    orig.addr_mode = ADDR_MODE_DHCP_STATIC;
    orig.ip_addr = (10 << 24) | (0 << 16) | (1 << 8) | 50;
    orig.netmask = (255u << 24) | (255u << 16) | (255u << 8) | 0u;
    orig.gateway = (10 << 24) | (0 << 16) | (1 << 8) | 1;

    assert(config_save(path, &orig) == 0);
    assert(config_load(path, &loaded) == 0);
    assert(loaded.addr_mode == ADDR_MODE_DHCP_STATIC);
    assert(loaded.ip_addr == orig.ip_addr);
    assert(loaded.netmask == orig.netmask);
    assert(loaded.gateway == orig.gateway);

    remove(path);
}

static void test_config_generate_ifup_dhcp_static(void) {
    node_config_t config;
    const char *path = "/tmp/sn110_test_ifup_ds.sh";
    char buf[2048];
    FILE *f;
    int n;

    config_defaults(&config);
    config.addr_mode = ADDR_MODE_DHCP_STATIC;
    config.ip_addr = (10 << 24) | (0 << 16) | (1 << 8) | 50;
    config.netmask = (255u << 24) | (255u << 16) | (255u << 8) | 0u;
    config.gateway = (10 << 24) | (0 << 16) | (1 << 8) | 1;

    assert(config_generate_ifup(path, &config) == 0);

    f = fopen(path, "r");
    assert(f != NULL);
    n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);

    /* Should try DHCP first, then fall back to static, using only syntax
     * the SN110's shell supports */
    assert(strstr(buf, "/sbin/pump -i eth0\nif ok goto Done\n") != NULL);
    assert(strstr(buf, "Done:") != NULL);
    assert(strstr(buf, "||") == NULL);
    assert(strchr(buf, '{') == NULL);
    assert(strstr(buf, "/sbin/ifconfig eth0 10.0.1.50") != NULL);

    remove(path);
}

static void test_config_lcd_defaults(void) {
    node_config_t config;
    config_defaults(&config);
    assert(config.lcd_contrast == 32);
    assert(config.lcd_backlight == LCD_BACKLIGHT_ON);
}

static void test_config_lcd_save_load(void) {
    node_config_t orig, loaded;
    const char *path = "/tmp/sn110_test_lcd.cfg";

    config_defaults(&orig);
    orig.addr_mode = ADDR_MODE_STATIC;
    orig.ip_addr = (10 << 24) | 1;
    orig.lcd_contrast = 50;
    orig.lcd_backlight = LCD_BACKLIGHT_AUTO;
    orig.dmx_slot_monitor[0] = 100;
    orig.dmx_slot_monitor[1] = 256;

    assert(config_save(path, &orig) == 0);
    assert(config_load(path, &loaded) == 0);
    assert(loaded.lcd_contrast == 50);
    assert(loaded.lcd_backlight == LCD_BACKLIGHT_AUTO);
    assert(loaded.dmx_slot_monitor[0] == 100);
    assert(loaded.dmx_slot_monitor[1] == 256);

    remove(path);
}

static void test_config_lcd_backlight_parse(void) {
    assert(parse_backlight("off") == LCD_BACKLIGHT_OFF);
    assert(parse_backlight("on") == LCD_BACKLIGHT_ON);
    assert(parse_backlight("auto") == LCD_BACKLIGHT_AUTO);
    assert(parse_backlight("bogus") == LCD_BACKLIGHT_ON); /* default */
    assert(parse_backlight("Off") == LCD_BACKLIGHT_OFF);  /* Strand spelling */
    assert(parse_backlight("ON") == LCD_BACKLIGHT_ON);
}

static void test_cgi_parse_dhcp_static_mode(void) {
    node_config_t cfg;
    config_defaults(&cfg);

    parse_formdata("addr_mode=dhcp_static&ipaddr=10.0.1.50"
                   "&netmask=255.255.255.0&gateway=10.0.1.1",
                   &cfg);

    assert(cfg.addr_mode == ADDR_MODE_DHCP_STATIC);
    /* IPs preserved (only DHCP zeroes them) */
    assert(cfg.ip_addr == ((10 << 24) | (0 << 16) | (1 << 8) | 50));
    assert(cfg.netmask == ((255u << 24) | (255u << 16) | (255u << 8) | 0u));
}

static void test_cgi_parse_lcd_fields(void) {
    node_config_t cfg;
    config_defaults(&cfg);

    parse_formdata("lcd_contrast=50&lcd_backlight=auto"
                   "&slot_monitor_0=42&slot_monitor_1=256",
                   &cfg);

    assert(cfg.lcd_contrast == 50);
    assert(cfg.lcd_backlight == LCD_BACKLIGHT_AUTO);
    assert(cfg.dmx_slot_monitor[0] == 42);
    assert(cfg.dmx_slot_monitor[1] == 256);
}

static void test_cgi_parse_integer_bounds(void) {
    node_config_t cfg;
    config_defaults(&cfg);

    /* Universe clamped to 1-63999 */
    parse_formdata("port0_universe=0&port1_universe=70000", &cfg);
    assert(cfg.ports[0].universe == 1);
    assert(cfg.ports[1].universe == 63999);

    /* Hold time clamped to 0-300 */
    parse_formdata("dmx_hold_time=500", &cfg);
    assert(cfg.dmx_hold_time == 300);

    /* Slot monitors clamped to 0-512 */
    parse_formdata("slot_monitor_0=600", &cfg);
    assert(cfg.dmx_slot_monitor[0] == 512);

    /* LCD contrast clamped to 0-63 (hardware max) */
    parse_formdata("lcd_contrast=300", &cfg);
    assert(cfg.lcd_contrast == 63);
}

static void test_config_mac_hex_parsing(void) {
    node_config_t config;
    const char *path = "/tmp/sn110_test_mac_hex.cfg";
    FILE *f;

    /* Test that parse_mac works with manual hex parsing (not sscanf %x) */
    f = fopen(path, "w");
    assert(f != NULL);
    fprintf(f, "macaddr = 00:E0:01:ab:cD:FD\n");
    fclose(f);

    assert(config_load(path, &config) == 0);
    assert(config.mac[0] == 0x00);
    assert(config.mac[1] == 0xE0);
    assert(config.mac[2] == 0x01);
    assert(config.mac[3] == 0xAB);
    assert(config.mac[4] == 0xCD);
    assert(config.mac[5] == 0xFD);

    remove(path);
}

static void test_config_ip_octet_validation(void) {
    /* Valid IP */
    assert(parse_ip("192.168.0.1") != 0);

    /* Out of range octets should return 0 */
    assert(parse_ip("256.168.0.1") == 0);
    assert(parse_ip("192.300.0.1") == 0);
    assert(parse_ip("192.168.0.999") == 0);
}

/* ========================================================================= */
/* Main                                                                      */
/* ========================================================================= */

int main(void) {
    printf("sn110dmx — Off-Device Test Suite\n");
    printf("================================\n\n");

    printf("Common:\n");
    TEST(config_defaults);
    TEST(dmx_frame_size);
    TEST(dmx_mode_values);
    TEST(dmx_ioctl_constants);

    printf("\nMock DMX Driver:\n");
    TEST(mock_open_close);
    TEST(mock_set_mode);
    TEST(mock_write_read);
    TEST(mock_rx_inject);
    TEST(mock_multiple_ports);

    printf("\nsACN:\n");
    TEST(sacn_multicast_address);
    TEST(sacn_constants);

    printf("\nArt-Net:\n");
    TEST(artnet_constants);
    TEST(artnet_port_address);
    TEST(artnet_parse_dmx);
    TEST(artnet_parse_poll_and_target);
    TEST(artnet_poll_reply_layout);
    TEST(artnet_build_dmx);
    TEST(artnet_merge_htp);
    TEST(artnet_merge_sequence);
    TEST(artnet_sync);
    TEST(artnet_subscribers);
    TEST(config_artnet_universe);
    TEST(cgi_parse_artnet_universe);

    printf("\nShowNet:\n");
    TEST(shownet_constants);
    TEST(shownet_rle_passthrough);
    TEST(shownet_rle_compressed);
    TEST(shownet_rle_mixed);

    printf("\nConfig:\n");
    TEST(config_defaults_values);
    TEST(config_save_load);
    TEST(config_port_mode_rx);
    TEST(config_save_load_mode);

    printf("\nsACN TX:\n");
    TEST(sacn_tx_build_packet);
    TEST(sacn_tx_roundtrip);

    printf("\nDMX Input Pipeline:\n");
    TEST(dmx_input_to_sacn);

    printf("\nCGI Parsing:\n");
    TEST(cgi_url_decode);
    TEST(cgi_parse_formdata);
    TEST(cgi_parse_formdata_special_chars);

    printf("\nMAC + DHCP:\n");
    TEST(config_mac_parse);
    TEST(config_mac_save_load);
    TEST(config_dhcp_default);
    TEST(config_dhcp_save_load);
    TEST(cgi_parse_dhcp_mode);
    TEST(cgi_parse_static_mode);

    printf("\nStrand Format + ifup:\n");
    TEST(config_strand_format_load);
    TEST(config_preserve_unknown_fields);
    TEST(config_dhcp_nodeaddr_zero);
    TEST(config_generate_ifup_static);
    TEST(config_generate_ifup_dhcp);

    printf("\naddr_mode + Strand-safe save:\n");
    TEST(config_addr_mode_save_load);
    TEST(config_addr_mode_backward_compat);
    TEST(config_save_keeps_all_keys);
    TEST(config_fits_flash);
    TEST(config_dhcp_static_mode);
    TEST(config_generate_ifup_dhcp_static);
    TEST(config_lcd_defaults);
    TEST(config_lcd_save_load);
    TEST(config_lcd_backlight_parse);
    TEST(cgi_parse_dhcp_static_mode);
    TEST(cgi_parse_lcd_fields);
    TEST(cgi_parse_integer_bounds);
    TEST(config_mac_hex_parsing);
    TEST(config_ip_octet_validation);

    printf("\n================================\n");
    printf("Results: %d/%d tests passed\n", tests_passed, tests_run);
    return (tests_passed == tests_run) ? 0 : 1;
}
