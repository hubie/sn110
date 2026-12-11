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
#include "shownet/shownet.h"
#include "config/config.h"
#include "lcd/lcd.h"
#include "rxhealth/rxhealth.h"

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

/* Hold timer tracking — set when source timeout first detected per port.
 * Read by both dmx_output_cycle() (blackout decision) and LCD state
 * population (hold countdown display). Keep semantics in sync. */
static uint32_t g_hold_start_ms[DMX_MAX_PORTS];

/* LCD update pacing */
#define LCD_UPDATE_MS 1000
static uint32_t g_lcd_last_update_ms = 0;

/* DMX inputs getting frames back to back (desk at its fastest DMX speed) */
static rxh_t    g_rxh[DMX_MAX_PORTS];
static uint32_t g_rxh_last_ms = 0;
static char     g_status_text[96];   /* what STATUS_PATH holds now */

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

static void handle_artnet_packet(const artnet_dmx_packet_t *pkt)
{
    int port;
    g_artnet_rx_count++;
    for (port = 0; port < DMX_MAX_PORTS; port++) {
        if (g_config.ports[port].universe != pkt->universe)
            continue;
        if (g_config.ports[port].mode != DMX_MODE_TX)
            continue;

        memcpy(g_dmx_out[port].data, pkt->dmx_data, pkt->dmx_length);
        g_dmx_out[port].length = pkt->dmx_length;
        g_dmx_out[port].sequence = pkt->sequence;
        g_dmx_out[port].last_update_ms = now_ms();
    }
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

#ifndef HOST_BUILD
/* Read a small /proc file into buf (NUL-terminated). Returns length or -1. */
static int read_small_file(const char *path, char *buf, int size)
{
    int fd = open(path, O_RDONLY, 0), n, total = 0;

    if (fd < 0)
        return -1;
    while (total < size - 1 && (n = read(fd, buf + total, size - 1 - total)) > 0)
        total += n;
    close(fd);
    buf[total] = '\0';
    return total;
}

/*
 * Once a second: for each DMX input port, check whether it gets frames back
 * to back (see rxhealth.h). Fills the LCD snapshot and keeps STATUS_PATH up
 * to date for the web page; the file is written only when its text changes.
 */
static void check_rx_health(lcd_state_t *ls, uint32_t now)
{
    static char irqs[1024], dmx[1024];
    char text[sizeof(g_status_text)];
    int p, any_rx = 0, len = 0, fd;
    uint32_t dt = g_rxh_last_ms ? now - g_rxh_last_ms : LCD_UPDATE_MS;

    for (p = 0; p < DMX_MAX_PORTS; p++)
        if (g_config.ports[p].mode == DMX_MODE_RX)
            any_rx = 1;
    text[0] = '\0';
    if (any_rx && read_small_file("/proc/interrupts", irqs, sizeof(irqs)) > 0 &&
        read_small_file("/proc/dmx", dmx, sizeof(dmx)) > 0) {
        g_rxh_last_ms = now;
        for (p = 0; p < DMX_MAX_PORTS; p++) {
            rxh_sample_t smp;
            int drv = 1 - p;   /* /dev/dmx0 is the driver's port 1 */

            if (g_config.ports[p].mode != DMX_MODE_RX) {
                rxh_init(&g_rxh[p]);
                continue;
            }
            if (rxh_parse_interrupts(irqs, drv, &smp.irq, &smp.irq_dma) < 0 ||
                rxh_parse_proc_dmx(dmx, drv, &smp.pkt, &smp.drp) < 0)
                continue;   /* names not found (another driver): no report */
            rxh_update(&g_rxh[p], &smp, dt);
            ls->port[p].rx_warn = g_rxh[p].state;
            ls->port[p].rx_fps_x10 = g_rxh[p].warn_fps_x10;
            if (g_rxh[p].state != RXH_OK && len < (int)sizeof(text) - 32)
                len += snprintf(text + len, sizeof(text) - len, "port%d_rx=%s %u.%u\n",
                                p + 1, g_rxh[p].state == RXH_HALF ? "half" : "none",
                                (unsigned)(g_rxh[p].warn_fps_x10 / 10),
                                (unsigned)(g_rxh[p].warn_fps_x10 % 10));
        }
    }
    if (strcmp(text, g_status_text) == 0)
        return;
    memcpy(g_status_text, text, sizeof(text));
    if (!text[0]) {
        unlink(STATUS_PATH);
        return;
    }
    fd = open(STATUS_PATH ".new", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return;
    write(fd, text, len);
    close(fd);
    rename(STATUS_PATH ".new", STATUS_PATH);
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
        if (!g_sacn_tx_active[i])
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
                if (sacn_tx_send(&g_sacn_tx[i], g_dmx_in[i].data,
                                 g_dmx_in[i].length) == 0) {
                    g_dmx_in_last_send[i] = t;
                    g_sacn_tx_count++;
                }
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

        /* Send sACN */
        if (sacn_tx_send(&g_sacn_tx[i], frame, n) == 0) {
            g_dmx_in_last_send[i] = t;
            g_sacn_tx_count++;
        }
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
        LOG("Port %d: universe %d, mode %s", i, g_config.ports[i].universe, mode_str);
    }

    /* Initialize shared state */
    memset(g_dmx_out, 0, sizeof(g_dmx_out));
    memset(g_dmx_in, 0, sizeof(g_dmx_in));
    memset(g_sacn_tx_active, 0, sizeof(g_sacn_tx_active));
    memset(g_dmx_in_last_send, 0, sizeof(g_dmx_in_last_send));
    memset(g_hold_start_ms, 0, sizeof(g_hold_start_ms));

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
        artnet_sock = artnet_init(g_config.ip_addr, g_config.mac);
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
            int rate = g_config.ports[i].rate;
            int rc = ops->set_mode(dmx_fds[i], port_mode, rate);
            LOG("Port %d: %s fd=%d mode=%d rate=%d ioctl=%d",
                i, dev, dmx_fds[i], port_mode, rate, rc);
        }

        /* Initialize sACN transmitter for RX-mode ports */
        if (port_mode == DMX_MODE_RX) {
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
        /*
         * Read EVERY waiting packet, not just one. The loop runs about every
         * 10 ms (one kernel tick); taking one packet per pass could not keep
         * up with 40 packets/s per universe, so packets queued in the socket
         * and the output lagged by ~0.8 s (measured 2026-12-09 with a DMX
         * loopback). Sockets are non-blocking: select() is broken for UDP on
         * this Linux 2.0 kernel. RX_MAX_PER_PASS bounds the work per pass so
         * a flood cannot starve the DMX output.
         */
        if (sacn_sock >= 0) {
            static int recv_ok = 0, recv_bad = 0;
            static uint32_t last_recv_dbg = 0;
            int k, src;
            for (k = 0; k < RX_MAX_PER_PASS; k++) {
                sacn_packet_t sacn_pkt;
                src = sacn_receive(sacn_sock, &sacn_pkt);
                if (src == RX_NONE)
                    break;
                if (src == 0) {
                    handle_sacn_packet(&sacn_pkt);
                    recv_ok++;
                } else {
                    recv_bad++;
                }
            }
            if (now_ms() - last_recv_dbg > 5000) {
                last_recv_dbg = now_ms();
                LOG("DBG-SACN: recv ok=%d bad=%d", recv_ok, recv_bad);
            }
        }
        if (artnet_sock >= 0) {
            int k, rc;
            for (k = 0; k < RX_MAX_PER_PASS; k++) {
                artnet_dmx_packet_t artnet_pkt;
                rc = artnet_receive(artnet_sock, &artnet_pkt);
                if (rc == RX_NONE)
                    break;
                if (rc == 0)
                    handle_artnet_packet(&artnet_pkt);
            }
        }
        if (shownet_sock >= 0) {
            int k, rc;
            for (k = 0; k < RX_MAX_PER_PASS; k++) {
                shownet_packet_t shownet_pkt;
                rc = shownet_receive(shownet_sock, &shownet_pkt);
                if (rc == RX_NONE)
                    break;
                if (rc == 0)
                    handle_shownet_packet(&shownet_pkt);
            }
        }

        /* One kernel tick (HZ = 100). The DMX driver sends frames on its own
         * timer (DMX_FRAME_PERIOD_MS), so this only sets how quickly new data
         * reaches it: within about 10-20 ms. (23000 here used to round up to
         * 30 ms, a loop of only ~33 passes a second.) */
        usleep(10000);

        /* Write DMX output each cycle */
        dmx_output_cycle(ops, dmx_fds, dmx_last_write);

        /* Read DMX input and send sACN each cycle */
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
                    "sacn_rx=%d dmx_tx=%d sacn_tx=%d rd=%d\n"
                    "out0=%d,%d,%d len=%d out1=%d,%d,%d len=%d\n"
                    "in0=%d,%d,%d len=%d in1=%d,%d,%d len=%d\n",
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
                ls.ip_addr = g_config.ip_addr;
                memcpy(ls.mac, g_config.mac, 6);
                ls.addr_mode = g_config.addr_mode;
                ls.link_up = detect_link();

                for (p = 0; p < DMX_MAX_PORTS; p++) {
                    uint32_t age;
                    ls.port[p].mode = g_config.ports[p].mode;
                    ls.port[p].universe = g_config.ports[p].universe;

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
                check_rx_health(&ls, now);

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
