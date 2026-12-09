/*
 * sn110dmx — Main daemon for Strand SN110 open firmware
 *
 * Multi-protocol DMX gateway daemon supporting:
 *   - sACN (E1.31) — modern multicast streaming DMX
 *   - Art-Net — widely-used DMX over IP
 *   - ShowNet — legacy Strand protocol compatibility
 *
 * Architecture: single-threaded event loop
 *   1. select() on network sockets with 23ms timeout
 *   2. Process any received protocol packets → update DMX buffers
 *   3. Write fresh DMX data to /dev/dmxN hardware
 *   4. Check for source timeouts → zero DMX on timeout
 *
 * The ~23ms cycle gives ~44Hz DMX refresh rate, matching DMX512 spec.
 * Single-threaded avoids clone() instability on uClinux/Linux 2.0.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#include "common.h"
#include "dmx/dmx.h"
#include "sacn/sacn.h"
#include "sacn/sacn_tx.h"
#include "artnet/artnet.h"
#include "artnet/artnet_merge.h"
#include "artnet/artnet_subs.h"
#include "shownet/shownet.h"
#include "config/config.h"
#include "lcd/lcd.h"

#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>

#ifndef HOST_BUILD
#include <sys/ioctl.h>
#include <net/if.h>
#include <netinet/in.h>
#endif

/* PID file path — matches what /etc/rc watchdog checks */
#define PID_FILE "/var/run/lxnetdmx.pid"

#ifdef HOST_BUILD
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#define LOG(fmt, ...) fprintf(stderr, "[sn110dmx] " fmt "\n", ##__VA_ARGS__)
#else
#include <stdio.h>
#include <stdlib.h>
#include <sys/time.h>
#define LOG(fmt, ...) dprintf(2, "[sn110dmx] " fmt "\n", ##__VA_ARGS__)
#endif

/* ========================================================================= */
/* Global state (single-threaded — no mutex needed)                          */
/* ========================================================================= */

static dmx_frame_t  g_dmx_out[DMX_MAX_PORTS];    /* Network → DMX output */
static dmx_frame_t  g_dmx_in[DMX_MAX_PORTS];     /* DMX input → Network */
static sacn_tx_t    g_sacn_tx[DMX_MAX_PORTS];     /* sACN transmitters for RX ports */
static int          g_sacn_tx_active[DMX_MAX_PORTS]; /* 1 if sacn_tx initialized */
static uint32_t     g_dmx_in_last_send[DMX_MAX_PORTS]; /* Last sACN TX timestamp */
static volatile int    g_running = 1;
static node_config_t   g_config;
static uint32_t g_sacn_rx_count = 0;
static uint32_t g_artnet_rx_count = 0;
static uint32_t g_shownet_rx_count = 0;
static uint32_t g_dmx_tx_count = 0;
static uint32_t g_dmx_in_zero_count = 0;
static uint32_t g_sacn_tx_count = 0;
static int g_dmx_in_last_read = 0;

/* Art-Net state (active only when protocol = artnet) */
static int            g_artnet_sock = -1;
static artnet_merge_t g_artnet_merge[DMX_MAX_PORTS];  /* per TX port */
static artnet_sync_t  g_artnet_sync;
static artnet_subs_t  g_artnet_subs;                  /* who to send DMX input to */
static int            g_artnet_pending[DMX_MAX_PORTS]; /* merged data awaiting ArtSync */
static uint8_t        g_artnet_seq[DMX_MAX_PORTS];    /* ArtDmx sequence for RX ports */
static uint32_t       g_artnet_last_poll_ms = 0;
static uint32_t       g_artnet_tx_count = 0;
static uint32_t       g_artnet_poll_reply_count = 0;
static uint16_t       g_artnet_report_counter = 0;

/* Interface identity, refreshed once per second (DHCP may change the IP) */
static uint32_t g_my_ip = 0;
static uint8_t  g_my_mac[6];

/* Hold timer tracking — set when source timeout first detected per port.
 * Read by both dmx_output_cycle() (blackout decision) and LCD state
 * population (hold countdown display). Keep semantics in sync. */
static uint32_t g_hold_start_ms[DMX_MAX_PORTS];

/* LCD update pacing */
#define LCD_UPDATE_MS 1000
static uint32_t g_lcd_last_update_ms = 0;

/* ========================================================================= */
/* Timestamp helper                                                          */
/* ========================================================================= */

static uint32_t now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint32_t)(tv.tv_sec * 1000 + tv.tv_usec / 1000);
}

/* ========================================================================= */
/* Thread 1: Network receiver                                                */
/* ========================================================================= */

static void handle_sacn_packet(const sacn_packet_t *pkt)
{
    int port;
    if (pkt->start_code != 0)
        return; /* Only handle DMX start code 0 */

    g_sacn_rx_count++;

    for (port = 0; port < DMX_MAX_PORTS; port++) {
        if (g_config.ports[port].universe != pkt->universe)
            continue;
        if (g_config.ports[port].mode != DMX_MODE_TX)
            continue;

        /* Priority-based merging: higher priority wins */
        if (pkt->priority >= g_dmx_out[port].priority ||
            now_ms() - g_dmx_out[port].last_update_ms > SACN_TIMEOUT_MS) {
            memcpy(g_dmx_out[port].data, pkt->dmx_data, pkt->dmx_length);
            g_dmx_out[port].length = pkt->dmx_length;
            g_dmx_out[port].priority = pkt->priority;
            g_dmx_out[port].sequence = pkt->sequence;
            g_dmx_out[port].last_update_ms = now_ms();
        }
    }
}

/* ---- Art-Net ---------------------------------------------------------- */

/* Copy a port's merged Art-Net data into the DMX output frame */
static void artnet_commit(int port)
{
    memcpy(g_dmx_out[port].data, g_artnet_merge[port].data, DMX_UNIVERSE_SIZE);
    g_dmx_out[port].length = g_artnet_merge[port].length;
    g_dmx_out[port].priority = 0;           /* sACN-only concept */
    g_dmx_out[port].last_update_ms = now_ms();
    g_artnet_pending[port] = 0;
}

static void artnet_commit_pending(void)
{
    int port;
    for (port = 0; port < DMX_MAX_PORTS; port++)
        if (g_artnet_pending[port])
            artnet_commit(port);
}

static void handle_artnet_dmx(const artnet_dmx_t *d, uint32_t from_ip)
{
    int port;
    uint32_t t = now_ms();

    /* The node receives its own unicast/looped ArtDmx (DMX inputs); a TX
     * port on the same Port-Address must not echo it back out. */
    if (from_ip == g_my_ip)
        return;

    for (port = 0; port < DMX_MAX_PORTS; port++) {
        if (g_config.ports[port].mode != DMX_MODE_TX)
            continue;
        if (g_config.ports[port].artnet_universe != d->port_address)
            continue;
        if (!artnet_merge_apply(&g_artnet_merge[port], from_ip, d->physical,
                                d->sequence, d->data, d->length, t))
            continue;                       /* third source or out of order */

        g_artnet_rx_count++;
        artnet_sync_note_dmx(&g_artnet_sync, from_ip);
        if (artnet_sync_buffering(&g_artnet_sync))
            g_artnet_pending[port] = 1;     /* output on the next ArtSync */
        else
            artnet_commit(port);
    }
}

static int artnet_port_live(int port)
{
    uint32_t t = now_ms();
    if (g_config.ports[port].mode == DMX_MODE_TX)
        return g_dmx_out[port].last_update_ms > 0 &&
               (t - g_dmx_out[port].last_update_ms) < SOURCE_TIMEOUT_MS;
    if (g_config.ports[port].mode == DMX_MODE_RX)
        return g_dmx_in[port].last_update_ms > 0 &&
               (t - g_dmx_in[port].last_update_ms) < SOURCE_TIMEOUT_MS;
    return 0;
}

/* Answer an ArtPoll: one ArtPollReply per port, unicast to the poller */
static void handle_artnet_poll(const artnet_poll_t *poll, uint32_t from_ip)
{
    uint8_t reply[ARTNET_POLL_REPLY_LEN];
    char long_name[64];
    artnet_node_info_t node;
    int port, sent = 0;

    if (from_ip == g_my_ip)
        return;                             /* our own subscriber poll */

    snprintf(long_name, sizeof(long_name), "%s - Strand SN110, sn110dmx v" FW_VERSION,
             g_config.hostname);
    memset(&node, 0, sizeof(node));
    node.ip = g_my_ip;
    memcpy(node.mac, g_my_mac, 6);
    node.short_name = g_config.hostname;
    node.long_name = long_name;
    node.fw_version = 0x0003;               /* 0.3.x */
    node.dhcp_configured = (g_config.addr_mode == ADDR_MODE_DHCP);
    node.report_counter = g_artnet_report_counter++;

    for (port = 0; port < DMX_MAX_PORTS; port++) {
        artnet_port_info_t info;
        if (g_config.ports[port].mode == DMX_MODE_OFF)
            continue;
        info.mode = g_config.ports[port].mode;
        info.port_address = g_config.ports[port].artnet_universe;
        if (!artnet_poll_matches(poll, info.port_address))
            continue;
        info.data_active = artnet_port_live(port);
        info.merging = info.mode == DMX_MODE_TX &&
                       artnet_merge_is_merging(&g_artnet_merge[port], now_ms());
        artnet_build_poll_reply(reply, &node, &info, port);
        if (artnet_send(g_artnet_sock, from_ip, reply, ARTNET_POLL_REPLY_LEN) == 0) {
            g_artnet_poll_reply_count++;
            sent++;
        }
    }

    /* A node with no active ports still announces itself (untargeted polls) */
    if (sent == 0 && !poll->targeted) {
        artnet_port_info_t none;
        memset(&none, 0, sizeof(none));
        none.mode = DMX_MODE_OFF;
        artnet_build_poll_reply(reply, &node, &none, 0);
        artnet_send(g_artnet_sock, from_ip, reply, ARTNET_POLL_REPLY_LEN);
    }
}

static void handle_artnet_sync(uint32_t from_ip)
{
    int port, merging = 0;
    uint32_t t = now_ms();

    for (port = 0; port < DMX_MAX_PORTS; port++)
        if (g_config.ports[port].mode == DMX_MODE_TX &&
            artnet_merge_is_merging(&g_artnet_merge[port], t))
            merging = 1;
    if (artnet_sync_receive(&g_artnet_sync, from_ip, merging, t))
        artnet_commit_pending();
}

/* Drain the Art-Net socket (bounded): one packet per loop cycle is too few
 * for two universes at 44 Hz plus polls. */
static void artnet_poll_socket(void)
{
    uint8_t buf[ARTNET_DMX_MAX_LEN + 32];
    artnet_msg_t msg;
    uint32_t from_ip;
    int k, n;

    for (k = 0; k < 32; k++) {
        n = artnet_recv(g_artnet_sock, buf, sizeof(buf), &from_ip);
        if (n < 0)
            break;
        switch (artnet_parse(buf, n, &msg)) {
        case ARTNET_MSG_DMX:
            handle_artnet_dmx(&msg.u.dmx, from_ip);
            break;
        case ARTNET_MSG_POLL:
            handle_artnet_poll(&msg.u.poll, from_ip);
            break;
        case ARTNET_MSG_POLL_REPLY:
            if (from_ip != g_my_ip)
                artnet_subs_update(&g_artnet_subs, from_ip, &msg.u.reply, now_ms());
            break;
        case ARTNET_MSG_SYNC:
            handle_artnet_sync(from_ip);
            break;
        default:
            break;
        }
    }

    /* Leave sync mode after 4 s without ArtSync; release anything buffered */
    if (artnet_sync_tick(&g_artnet_sync, now_ms()))
        artnet_commit_pending();
}

/* Poll the network for subscribers while any DMX input is active */
static void artnet_subscriber_poll(void)
{
    uint8_t poll[ARTNET_POLL_LEN];
    uint32_t t = now_ms(), bcast;
    int port, any_rx = 0;

    for (port = 0; port < DMX_MAX_PORTS; port++)
        if (g_config.ports[port].mode == DMX_MODE_RX)
            any_rx = 1;
    if (!any_rx || g_my_ip == 0)
        return;
    if (g_artnet_last_poll_ms != 0 && t - g_artnet_last_poll_ms < ARTNET_POLL_INTERVAL_MS)
        return;
    g_artnet_last_poll_ms = t;

    /* Directed broadcast for our subnet (ArtPoll may be broadcast) */
    bcast = g_config.netmask ? (g_my_ip | ~g_config.netmask) : 0xFFFFFFFFu;
    artnet_build_poll(poll);
    artnet_send(g_artnet_sock, bcast, poll, ARTNET_POLL_LEN);
}

/* Unicast one ArtDmx from DMX input port to each subscriber of its address */
static int artnet_send_input(int port, const uint8_t *data, int len)
{
    uint8_t pkt[ARTNET_DMX_MAX_LEN];
    uint32_t ips[ARTNET_MAX_SUBS];
    int i, n, plen, sent = 0;

    n = artnet_subs_lookup(&g_artnet_subs, g_config.ports[port].artnet_universe,
                           ips, ARTNET_MAX_SUBS, now_ms());
    if (n == 0)
        return 0;                           /* no subscribers: nothing to send */

    if (++g_artnet_seq[port] == 0)
        g_artnet_seq[port] = 1;             /* 1..255; 0 means "no sequencing" */
    plen = artnet_build_dmx(pkt, g_artnet_seq[port], (uint8_t)port,
                            g_config.ports[port].artnet_universe, data, len);
    for (i = 0; i < n; i++)
        if (artnet_send(g_artnet_sock, ips[i], pkt, plen) == 0)
            sent++;
    g_artnet_tx_count += sent;
    return sent > 0 ? 0 : -1;
}

static void handle_shownet_packet(const shownet_packet_t *pkt)
{
    int port;
    /* ShowNet uses network slots (1-based). Map to ports by slot range. */
    uint16_t universe = (pkt->net_slot - 1) / DMX_UNIVERSE_SIZE;

    for (port = 0; port < DMX_MAX_PORTS; port++) {
        if (g_config.ports[port].universe != universe)
            continue;
        if (g_config.ports[port].mode != DMX_MODE_TX)
            continue;

        memcpy(g_dmx_out[port].data, pkt->dmx_data, pkt->dmx_length);
        g_dmx_out[port].length = pkt->dmx_length;
        g_dmx_out[port].last_update_ms = now_ms();
    }
}

/* ========================================================================= */
/* Signal handler                                                            */
/* ========================================================================= */

static void signal_handler(int sig)
{
    if (sig == 15) /* SIGTERM */
        g_running = 0;
}

/* ========================================================================= */
/* PID file management                                                       */
/* ========================================================================= */

#ifndef HOST_BUILD
static void write_pid_file(void)
{
    char buf[16];
    int fd, n;
    pid_t pid = getpid();

    n = snprintf(buf, sizeof(buf), "%d\n", (int)pid);
    fd = open(PID_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        write(fd, buf, n);
        close(fd);
    }
}

static void remove_pid_file(void)
{
    unlink(PID_FILE);
}
#endif

/* ========================================================================= */
/* Network interface detection (device only)                                 */
/* ========================================================================= */

#ifndef HOST_BUILD
/*
 * Query the IP address of eth0 via SIOCGIFADDR.
 * Returns host-byte-order IP, or 0 if not yet assigned.
 */
static uint32_t detect_ip(void)
{
    struct ifreq ifr;
    struct sockaddr_in *sin;
    int fd;

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return 0;

    memset(&ifr, 0, sizeof(ifr));
    memcpy(ifr.ifr_name, "eth0", 5);
    /* Linux 2.0 quirk: with sa_family AF_UNSPEC (0), SIOCGIFADDR returns
     * the hardware address instead of the IP. Ask for AF_INET explicitly. */
    ifr.ifr_addr.sa_family = AF_INET;

    if (ioctl(fd, SIOCGIFADDR, &ifr) < 0) {
        close(fd);
        return 0;
    }
    close(fd);

    sin = (struct sockaddr_in *)&ifr.ifr_addr;
    if (sin->sin_family != AF_INET)
        return 0;
    return ntohl(sin->sin_addr.s_addr);
}

/*
 * Check whether eth0 link is up via SIOCGIFFLAGS / IFF_RUNNING.
 * Returns 1 if link is up, 0 otherwise.
 *
 * IFF_RUNNING tracks carrier (cable plugged in) on modern Linux.
 * On Linux 2.0 / NS7520 it may not be supported — if so, we fall
 * back to IFF_UP, which is always set for a configured interface
 * and cannot detect cable loss. This means MODE_LINK_DOWN may be
 * unreachable on this hardware. Needs on-device verification.
 */
static int detect_link(void)
{
    struct ifreq ifr;
    int fd;

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return 1; /* assume up if we can't check */

    memset(&ifr, 0, sizeof(ifr));
    memcpy(ifr.ifr_name, "eth0", 5);

    if (ioctl(fd, SIOCGIFFLAGS, &ifr) < 0) {
        close(fd);
        return 1; /* assume up if ioctl fails */
    }
    close(fd);

    if (ifr.ifr_flags & IFF_RUNNING)
        return 1;
    /* IFF_UP is always set for a configured interface — this fallback
     * means we can't detect cable loss if IFF_RUNNING is unsupported. */
    if (ifr.ifr_flags & IFF_UP)
        return 1;
    return 0;
}
#endif

/* ========================================================================= */
/* DMX output — write fresh data to hardware ports                           */
/* ========================================================================= */

/*
 * DMX TX uses open→write→close per frame.
 * The kernel driver transmits the buffered data when the fd is closed.
 * This matches the factory dmxtst "test" mode behavior.
 */
static void dmx_tx_write(const dmx_ops_t *ops, int *fds, int port,
                          const uint8_t *data, int len)
{
    const char *dev = (port == 0) ? DMX_DEVICE_0 : DMX_DEVICE_1;
    int fd;

    /* Close previous fd (triggers TX of any buffered data) */
    if (fds[port] >= 0)
        close(fds[port]);

    /* Open fresh, write, close to trigger transmission */
    fd = open(dev, O_RDWR);
    if (fd < 0)
        return;

    write(fd, data, len);
    close(fd);

    /* Reopen for next cycle */
    fds[port] = open(dev, O_RDWR);
}

static void dmx_output_cycle(const dmx_ops_t *ops, int *fds,
                             uint32_t *last_write)
{
    uint32_t t = now_ms();
    uint8_t frame[DMX_UNIVERSE_SIZE];
    int i;

    for (i = 0; i < DMX_MAX_PORTS; i++) {
        if (fds[i] < 0)
            continue;
        if (g_config.ports[i].mode != DMX_MODE_TX)
            continue;

        /* Check if we have fresh data */
        if (g_dmx_out[i].last_update_ms > last_write[i]) {
            memcpy(frame, g_dmx_out[i].data, DMX_UNIVERSE_SIZE);
            last_write[i] = g_dmx_out[i].last_update_ms;
            g_hold_start_ms[i] = 0; /* source recovered — reset hold */

            dmx_tx_write(ops, fds, i, frame, DMX_UNIVERSE_SIZE);
            g_dmx_tx_count++;
        } else {
            /* Check for source timeout → hold → blackout */
            uint32_t age = t - g_dmx_out[i].last_update_ms;
            int source_lost = (g_dmx_out[i].last_update_ms > 0) &&
                              (age > SOURCE_TIMEOUT_MS);

            if (source_lost) {
                /* Start hold timer on first detection */
                if (g_hold_start_ms[i] == 0)
                    g_hold_start_ms[i] = t;

                /* Check if hold period expired */
                if ((t - g_hold_start_ms[i]) >
                    (uint32_t)g_config.dmx_hold_time * 1000) {
                    /* Blackout */
                    memset(g_dmx_out[i].data, 0, DMX_UNIVERSE_SIZE);
                    g_dmx_out[i].last_update_ms = 0;
                    g_dmx_out[i].priority = 0;
                    g_hold_start_ms[i] = 0;
                    memset(frame, 0, DMX_UNIVERSE_SIZE);
                    dmx_tx_write(ops, fds, i, frame, DMX_UNIVERSE_SIZE);
                }
                /* else: still in hold period, keep outputting last data */
            }
        }
    }
}

/* ========================================================================= */
/* DMX input — read hardware ports and send sACN                             */
/* ========================================================================= */

#define SACN_KEEPALIVE_MS 900  /* Re-send if no change within 900ms */

/* Send one DMX input frame in the active protocol. Returns 0 if sent. */
static int send_input(int port, const uint8_t *data, int len)
{
    if (g_config.active_protocol == PROTO_ARTNET && g_artnet_sock >= 0)
        return artnet_send_input(port, data, len);
    if (g_sacn_tx_active[port]) {
        if (sacn_tx_send(&g_sacn_tx[port], data, len) == 0) {
            g_sacn_tx_count++;
            return 0;
        }
    }
    return -1;
}

static int input_enabled(int port)
{
    if (g_config.active_protocol == PROTO_ARTNET)
        return g_artnet_sock >= 0;
    return g_sacn_tx_active[port];
}

static void dmx_input_cycle(const dmx_ops_t *ops, int *fds)
{
    uint32_t t = now_ms();
    uint8_t frame[DMX_UNIVERSE_SIZE];
    int i, n;

    for (i = 0; i < DMX_MAX_PORTS; i++) {
        if (fds[i] < 0)
            continue;
        if (g_config.ports[i].mode != DMX_MODE_RX)
            continue;
        if (!input_enabled(i))
            continue;

        /* Non-blocking read from DMX port */
        n = ops->read_frame(fds[i], frame, DMX_UNIVERSE_SIZE);
        g_dmx_in_last_read = n; /* track for debug */
        if (n <= 0) {
            g_dmx_in_zero_count++;
            /* No data available — check keep-alive */
            if (g_dmx_in[i].length > 0 &&
                (t - g_dmx_in_last_send[i]) > SACN_KEEPALIVE_MS) {
                /* Re-send last data as keep-alive */
                if (send_input(i, g_dmx_in[i].data, g_dmx_in[i].length) == 0)
                    g_dmx_in_last_send[i] = t;
            }
            continue;
        }

        /* Check if data changed or keep-alive needed */
        if (n == g_dmx_in[i].length &&
            memcmp(frame, g_dmx_in[i].data, n) == 0 &&
            (t - g_dmx_in_last_send[i]) < SACN_KEEPALIVE_MS) {
            continue; /* Same data, no keep-alive needed yet */
        }

        /* Update stored frame */
        memcpy(g_dmx_in[i].data, frame, n);
        g_dmx_in[i].length = n;
        g_dmx_in[i].last_update_ms = t;

        /* Send in the active protocol */
        if (send_input(i, frame, n) == 0)
            g_dmx_in_last_send[i] = t;
    }
}

/* ========================================================================= */
/* Main — single-threaded event loop                                         */
/* ========================================================================= */


/* ========================================================================= */
/* DHCP IP polling (device only)                                             */
/* ========================================================================= */

#ifndef HOST_BUILD
/*
 * Poll eth0 for a newly-acquired DHCP IP address.
 * Updates g_config.ip_addr when an address appears.
 * Called once per second from the main loop, before LCD snapshot.
 */
static void poll_dhcp_ip(void)
{
    uint32_t detected;

    if (g_config.ip_addr != 0)
        return; /* already have an IP */

    detected = detect_ip();
    if (detected != 0) {
        g_config.ip_addr = detected;
        LOG("DHCP acquired IP: %u.%u.%u.%u",
            (detected >> 24) & 0xff,
            (detected >> 16) & 0xff,
            (detected >> 8)  & 0xff,
            detected & 0xff);
    }
}
#endif

/*
 * Refresh the interface IP and MAC reported in ArtPollReply. The IP comes
 * from eth0 (it may differ from the configured one under DHCP).
 */
static void refresh_identity(void)
{
#ifndef HOST_BUILD
    uint32_t ip = detect_ip();
    g_my_ip = ip ? ip : g_config.ip_addr;
    {
        struct ifreq ifr;
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd >= 0) {
            memset(&ifr, 0, sizeof(ifr));
            memcpy(ifr.ifr_name, "eth0", 5);
            if (ioctl(fd, SIOCGIFHWADDR, &ifr) == 0)
                memcpy(g_my_mac, ifr.ifr_hwaddr.sa_data, 6);
            close(fd);
        }
    }
#else
    g_my_ip = g_config.ip_addr;
#endif
    {
        static const uint8_t zero[6] = {0};
        if (memcmp(g_my_mac, zero, 6) == 0)
            memcpy(g_my_mac, g_config.mac, 6);
    }
}

int main(int argc, char *argv[])
{
    const char *config_path = CONFIG_FILE_PATH;
    const dmx_ops_t *ops;
    int sacn_sock = -1, artnet_sock = -1, shownet_sock = -1;
    int dmx_fds[DMX_MAX_PORTS];
    uint32_t dmx_last_write[DMX_MAX_PORTS] = {0};
    int i;

    LOG("sn110dmx v" FW_VERSION " — Open-source DMX gateway");
    LOG("Strand SN110 multi-protocol firmware");

    /* Parse optional config path argument */
    if (argc > 1)
        config_path = argv[1];

    /* Load configuration */
    if (config_load(config_path, &g_config) < 0) {
        LOG("No config at %s, using defaults", config_path);
        config_defaults(&g_config);
    }

    LOG("Protocol: %s", g_config.active_protocol == PROTO_SACN ? "sACN" :
        g_config.active_protocol == PROTO_ARTNET ? "Art-Net" :
        g_config.active_protocol == PROTO_SHOWNET ? "ShowNet" : "none");
    for (i = 0; i < DMX_MAX_PORTS; i++) {
        const char *mode_str = g_config.ports[i].mode == DMX_MODE_TX ? "TX" :
                               g_config.ports[i].mode == DMX_MODE_RX ? "RX" : "OFF";
        LOG("Port %d: sACN universe %d, Art-Net address %d, mode %s", i,
            g_config.ports[i].universe, g_config.ports[i].artnet_universe, mode_str);
    }

    /* Initialize shared state */
    memset(g_dmx_out, 0, sizeof(g_dmx_out));
    memset(g_dmx_in, 0, sizeof(g_dmx_in));
    memset(g_sacn_tx_active, 0, sizeof(g_sacn_tx_active));
    memset(g_dmx_in_last_send, 0, sizeof(g_dmx_in_last_send));
    memset(g_hold_start_ms, 0, sizeof(g_hold_start_ms));
    for (i = 0; i < DMX_MAX_PORTS; i++)
        artnet_merge_init(&g_artnet_merge[i]);
    artnet_sync_init(&g_artnet_sync);
    artnet_subs_init(&g_artnet_subs);
    memset(g_artnet_pending, 0, sizeof(g_artnet_pending));
    memset(g_artnet_seq, 0, sizeof(g_artnet_seq));
    refresh_identity();

    /* Install signal handlers for clean shutdown */
    signal(SIGTERM, signal_handler);
    signal(SIGINT, signal_handler);
    signal(SIGPIPE, SIG_IGN); /* ignore broken pipe from stderr writes */

#ifndef HOST_BUILD
    write_pid_file();
    lcd_init(g_config.lcd_contrast, g_config.lcd_backlight);
    g_lcd_last_update_ms = now_ms();
#endif

    /* Initialize protocol sockets */
    if (g_config.active_protocol == PROTO_SACN) {
        sacn_sock = sacn_init(g_config.ports[0].universe);
        if (sacn_sock < 0)
            LOG("WARNING: failed to init sACN socket");
    } else if (g_config.active_protocol == PROTO_ARTNET) {
        artnet_sock = artnet_init();
        g_artnet_sock = artnet_sock;
        if (artnet_sock < 0)
            LOG("WARNING: failed to init Art-Net");
    } else if (g_config.active_protocol == PROTO_SHOWNET) {
        shownet_sock = shownet_init();
        if (shownet_sock < 0)
            LOG("WARNING: failed to init ShowNet");
    }

    /* Open and configure DMX ports */
    ops = dmx_get_ops();
    for (i = 0; i < DMX_MAX_PORTS; i++) {
        const char *dev = (i == 0) ? DMX_DEVICE_0 : DMX_DEVICE_1;
        int port_mode = g_config.ports[i].mode;

        if (port_mode == DMX_MODE_OFF) {
            dmx_fds[i] = -1;
            continue;
        }

        dmx_fds[i] = ops->open(dev);
        if (dmx_fds[i] < 0) {
            LOG("WARNING: cannot open %s", dev);
            continue;
        }
        {
            int rc = ops->set_mode(dmx_fds[i], port_mode);
            LOG("Port %d: %s fd=%d mode=%d ioctl=%d",
                i, dev, dmx_fds[i], port_mode, rc);
        }

        /* sACN transmitter for RX-mode ports (Art-Net inputs use the
         * Art-Net socket and the subscriber table instead) */
        if (port_mode == DMX_MODE_RX && g_config.active_protocol == PROTO_SACN) {
            char src_name[64];
            snprintf(src_name, sizeof(src_name), "SN110 Port %d", i);
            if (sacn_tx_init(&g_sacn_tx[i], g_config.ports[i].universe,
                             src_name) == 0) {
                g_sacn_tx_active[i] = 1;
            } else {
                LOG("WARNING: sacn_tx_init failed for port %d", i);
            }
        }
    }

    LOG("Running. Send SIGTERM to stop.");

    /* ---- Main event loop ---- */
    while (g_running) {
        /*
         * Poll protocol sockets directly — non-blocking recv().
         * (select() is broken for UDP on this Linux 2.0 kernel)
         */
        if (sacn_sock >= 0) {
            sacn_packet_t sacn_pkt;
            int src = sacn_receive(sacn_sock, &sacn_pkt);
            if (src == 0)
                handle_sacn_packet(&sacn_pkt);
            /* Track recv results for debug */
            {
                static int recv_ok = 0, recv_fail = 0;
                static uint32_t last_recv_dbg = 0;
                if (src == 0) recv_ok++;
                else recv_fail++;
                if (now_ms() - last_recv_dbg > 5000) {
                    last_recv_dbg = now_ms();
                    LOG("DBG-SACN: recv ok=%d fail=%d", recv_ok, recv_fail);
                }
            }
        }
        if (artnet_sock >= 0) {
            artnet_poll_socket();
            artnet_subscriber_poll();
        }
        if (shownet_sock >= 0) {
            shownet_packet_t shownet_pkt;
            if (shownet_receive(shownet_sock, &shownet_pkt) == 0)
                handle_shownet_packet(&shownet_pkt);
        }

        /* Pace the loop at ~44Hz DMX refresh rate */
        usleep(23000);

        /* Write DMX output each cycle */
        dmx_output_cycle(ops, dmx_fds, dmx_last_write);

        /* Read DMX input and send it (sACN or Art-Net) each cycle */
        dmx_input_cycle(ops, dmx_fds);

        /* Periodic debug dump every ~5 seconds — write to file */
        {
            static uint32_t last_debug = 0;
            uint32_t now = now_ms();
            if (now - last_debug > 5000) {
                char dbg[512];
                int dlen, dfd;
                last_debug = now;
                LOG("DBG: sacn_rx=%d dmx_tx=%d in_zero=%d sacn_tx=%d rd=%d",
                    (int)g_sacn_rx_count, (int)g_dmx_tx_count,
                    (int)g_dmx_in_zero_count, (int)g_sacn_tx_count,
                    g_dmx_in_last_read);
                LOG("DBG: out[0] ch1-3: %d %d %d  len=%d",
                    g_dmx_out[0].data[0], g_dmx_out[0].data[1],
                    g_dmx_out[0].data[2], g_dmx_out[0].length);
                LOG("DBG: in[1] ch1-3: %d %d %d  len=%d",
                    g_dmx_in[1].data[0], g_dmx_in[1].data[1],
                    g_dmx_in[1].data[2], g_dmx_in[1].length);

                /* Dump sACN recv stats to file */
                sacn_dump_recv_stats();

                /* Also write to /tmp/dbg.txt for easy retrieval */
                dlen = snprintf(dbg, sizeof(dbg),
                    "my_ip=%u.%u.%u.%u cfg_ip=%u.%u.%u.%u mac=%02x:%02x:%02x:%02x:%02x:%02x\n"
                    "artnet_rx=%d artnet_tx=%d artnet_replies=%d\n"
                    "sacn_rx=%d dmx_tx=%d sacn_tx=%d rd=%d\n"
                    "out0=%d,%d,%d len=%d out1=%d,%d,%d len=%d\n"
                    "in0=%d,%d,%d len=%d in1=%d,%d,%d len=%d\n",
                    (unsigned)(g_my_ip >> 24), (unsigned)(g_my_ip >> 16) & 0xFF,
                    (unsigned)(g_my_ip >> 8) & 0xFF, (unsigned)g_my_ip & 0xFF,
                    (unsigned)(g_config.ip_addr >> 24), (unsigned)(g_config.ip_addr >> 16) & 0xFF,
                    (unsigned)(g_config.ip_addr >> 8) & 0xFF, (unsigned)g_config.ip_addr & 0xFF,
                    g_my_mac[0], g_my_mac[1], g_my_mac[2], g_my_mac[3], g_my_mac[4], g_my_mac[5],
                    (int)g_artnet_rx_count, (int)g_artnet_tx_count,
                    (int)g_artnet_poll_reply_count,
                    (int)g_sacn_rx_count, (int)g_dmx_tx_count,
                    (int)g_sacn_tx_count, g_dmx_in_last_read,
                    g_dmx_out[0].data[0], g_dmx_out[0].data[1],
                    g_dmx_out[0].data[2], g_dmx_out[0].length,
                    g_dmx_out[1].data[0], g_dmx_out[1].data[1],
                    g_dmx_out[1].data[2], g_dmx_out[1].length,
                    g_dmx_in[0].data[0], g_dmx_in[0].data[1],
                    g_dmx_in[0].data[2], g_dmx_in[0].length,
                    g_dmx_in[1].data[0], g_dmx_in[1].data[1],
                    g_dmx_in[1].data[2], g_dmx_in[1].length);
                dfd = open("/tmp/dbg.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (dfd >= 0) {
                    write(dfd, dbg, dlen);
                    close(dfd);
                }
            }
        }

        /* Refresh LCD status display once per second */
#ifndef HOST_BUILD
        {
            uint32_t now = now_ms();
            if (now - g_lcd_last_update_ms >= LCD_UPDATE_MS) {
                lcd_state_t ls;
                int p;

                g_lcd_last_update_ms = now;

                /* Populate LCD state snapshot */
                memset(&ls, 0, sizeof(ls));
                memcpy(ls.hostname, g_config.hostname,
                       sizeof(ls.hostname));
                ls.hostname[sizeof(ls.hostname) - 1] = '\0';
                poll_dhcp_ip();
                refresh_identity();
                ls.ip_addr = g_config.ip_addr;
                memcpy(ls.mac, g_config.mac, 6);
                ls.addr_mode = g_config.addr_mode;
                ls.link_up = detect_link();

                for (p = 0; p < DMX_MAX_PORTS; p++) {
                    uint32_t age;
                    ls.port[p].mode = g_config.ports[p].mode;
                    ls.port[p].artnet = (g_config.active_protocol == PROTO_ARTNET);
                    ls.port[p].universe = ls.port[p].artnet
                        ? g_config.ports[p].artnet_universe
                        : g_config.ports[p].universe;

                    if (g_config.ports[p].mode == DMX_MODE_TX) {
                        /* TX port: receiving sACN → outputting DMX */
                        age = (g_dmx_out[p].last_update_ms > 0)
                              ? (now - g_dmx_out[p].last_update_ms) : 0;
                        ls.port[p].live = (g_dmx_out[p].last_update_ms > 0)
                                          && (age < SOURCE_TIMEOUT_MS);
                        ls.port[p].held = (g_hold_start_ms[p] > 0);
                        if (ls.port[p].held) {
                            uint32_t elapsed = now - g_hold_start_ms[p];
                            uint32_t total = (uint32_t)g_config.dmx_hold_time * 1000;
                            ls.port[p].hold_remaining_ms =
                                (elapsed < total) ? (total - elapsed) : 0;
                        }
                    } else if (g_config.ports[p].mode == DMX_MODE_RX) {
                        /* RX port: reading DMX → sending sACN */
                        ls.port[p].live = (g_dmx_in[p].last_update_ms > 0);
                    }
                    /* DMX_MODE_OFF: all zeros from memset */
                }

                lcd_update(&ls);
            }
        }
#endif
    }

    /* Shutdown */
    LOG("Shutting down...");

    if (sacn_sock >= 0) sacn_cleanup(sacn_sock);
    if (artnet_sock >= 0) artnet_cleanup(artnet_sock);
    if (shownet_sock >= 0) shownet_cleanup(shownet_sock);

    for (i = 0; i < DMX_MAX_PORTS; i++) {
        if (g_sacn_tx_active[i])
            sacn_tx_cleanup(&g_sacn_tx[i]);
        if (dmx_fds[i] >= 0)
            ops->close(dmx_fds[i]);
    }

#ifndef HOST_BUILD
    lcd_shutdown();
    remove_pid_file();
#endif

    LOG("Shutdown complete.");
    return 0;
}
