/*
 * cgi_config — Web configuration CGI for SN110
 *
 * Single CGI binary that handles both GET (show form) and POST (save config).
 * Called by the device's httpd via shell-script wrappers (cfgget.cgi, cfgpost.cgi).
 *
 * NOTE: The device httpd generates HTTP headers itself — CGI programs output
 * raw HTML only (no Content-type header). Confirmed by examining original
 * Strand CGI binaries.
 *
 * Reuses config_load()/config_save() from src/config/config.c.
 * Uses getenv() (from minilib) to read REQUEST_METHOD and CONTENT_LENGTH.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#include "../common.h"
#include "../config/config.h"
#include "cgi_parse.h"
#include "../rxhealth/rxhealth.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/ioctl.h>

/* ioctl constants for reading MAC from network interface */
#define SIOCGIFHWADDR 0x8927
#define IFNAMSIZ      16

struct ifreq {
    char           ifr_name[IFNAMSIZ];
    struct sockaddr ifr_hwaddr;
};

/* Read MAC address from eth0 network interface via ioctl */
static void read_iface_mac(uint8_t *mac)
{
    struct ifreq ifr;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return;

    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, "eth0", IFNAMSIZ - 1);

    if (ioctl(fd, SIOCGIFHWADDR, &ifr) == 0)
        memcpy(mac, ifr.ifr_hwaddr.sa_data, 6);

    close(fd);
}

/* IP address formatting helper */
#define IP_A(ip) (((ip) >> 24) & 0xFF)
#define IP_B(ip) (((ip) >> 16) & 0xFF)
#define IP_C(ip) (((ip) >>  8) & 0xFF)
#define IP_D(ip) ( (ip)        & 0xFF)

/* HTML entity escaping for XSS prevention */
static void html_escape(const char *s)
{
    while (*s) {
        switch (*s) {
        case '&':  printf("&amp;");  break;
        case '<':  printf("&lt;");   break;
        case '>':  printf("&gt;");   break;
        case '"':  printf("&quot;"); break;
        case '\'': printf("&#39;");  break;
        default:   printf("%c", *s); break;
        }
        s++;
    }
}

/* Output rate dropdown for one port. A rate set by hand in the config file
 * that is not in the list is shown as an extra option, so a save keeps it. */
static void rate_select(int port, int rate)
{
    /* Rates the driver produces exactly (see dmx_period_ms) */
    static const int choices[] = { 0, 33, 28, 24, 20, 15, 10, 5, 1 };
    int i, found = 0;

    printf("<div class=\"row\"><label>Output Rate</label>"
           "<select name=\"port%d_rate\">", port);
    for (i = 0; i < (int)(sizeof(choices) / sizeof(choices[0])); i++) {
        if (choices[i] == rate)
            found = 1;
        if (choices[i] == 0)
            printf("<option value=\"max\"%s>Maximum (39 frames/s)</option>",
                   rate == 0 ? " selected" : "");
        else
            printf("<option value=\"%d\"%s>%d frames/s</option>", choices[i],
                   choices[i] == rate ? " selected" : "", choices[i]);
    }
    if (!found)
        printf("<option value=\"%d\" selected>%d frames/s</option>", rate, rate);
    printf("</select></div>\n");
    printf("<p class=\"note\">TX only. Use a slower rate for older dimmers "
           "or fixtures that flicker at full speed.</p>\n");
}

static void emit_css(void)
{
    printf("<style>\n");
    printf("*{box-sizing:border-box;margin:0;padding:0}\n");
    printf("body{font-family:-apple-system,sans-serif;background:#1a1a2e;color:#e0e0e0;padding:0}\n");
    printf(".header{background:#16213e;padding:14px 24px;border-bottom:2px solid #0f3460;"
           "display:flex;justify-content:space-between;align-items:center}\n");
    printf(".header h1{font-size:1.3em;color:#e94560;font-weight:600}\n");
    printf(".mac{font-family:'Courier New',monospace;color:#8a8a9a;font-size:0.95em}\n");
    printf("form{max-width:560px;margin:20px auto;padding:0 16px}\n");
    printf("fieldset{border:1px solid #2a2a4a;border-radius:6px;padding:14px 16px;margin-bottom:16px;background:#16213e}\n");
    printf("legend{color:#e94560;font-weight:600;padding:0 8px;font-size:0.95em}\n");
    printf(".row{display:flex;align-items:center;margin:8px 0}\n");
    printf(".row label{width:130px;text-align:right;padding-right:12px;font-size:0.9em;color:#b0b0c0;flex-shrink:0}\n");
    printf(".row input[type=text],.row input[type=number],.row select"
           "{flex:1;padding:6px 8px;border:1px solid #2a2a4a;border-radius:4px;"
           "background:#0f0f23;color:#e0e0e0;font-size:0.9em}\n");
    printf(".radio-group{display:flex;gap:16px;flex:1}\n");
    printf(".radio-group label{width:auto;text-align:left;padding-right:0;cursor:pointer}\n");
    printf(".note{font-size:0.8em;color:#7a7a8a;margin:4px 0 4px 142px}\n");
    printf("input[type=submit]{display:block;width:100%%;padding:10px;margin:8px auto 24px;"
           "background:#e94560;color:#fff;border:none;border-radius:6px;"
           "font-size:1em;font-weight:600;cursor:pointer}\n");
    printf("input[type=submit]:hover{background:#c73650}\n");
    printf("a{color:#e94560}\n");
    printf("input[readonly]{opacity:0.45;border-color:#1a1a2e !important;cursor:default}\n");
    printf(".warn{max-width:528px;margin:12px auto 0;padding:10px 16px;border:1px solid #e9a045;border-radius:6px;background:#3a2a10;color:#f3d9a4;font-size:0.9em;line-height:1.4}\n");
    printf("</style>\n");
}

static void emit_header(const node_config_t *cfg, const char *subtitle)
{
    printf("<!DOCTYPE html>\n<html><head><title>");
    html_escape(cfg->hostname);
    if (subtitle) {
        printf(" — ");
        html_escape(subtitle);
    }
    printf("</title>\n");
    emit_css();
    printf("</head><body>\n");
    printf("<div class=\"header\">\n");
    printf("<h1>");
    html_escape(cfg->hostname);
    printf("</h1>\n");
    printf("<span class=\"mac\">MAC %02X:%02X:%02X:%02X:%02X:%02X</span>\n",
           cfg->mac[0], cfg->mac[1], cfg->mac[2],
           cfg->mac[3], cfg->mac[4], cfg->mac[5]);
    printf("</div>\n");
}

static void emit_nav(const char *current_page)
{
    printf("<div style=\"max-width:560px;margin:12px auto 0;padding:0 16px;"
           "font-size:0.9em\">\n");
    if (strcmp(current_page, "config") == 0)
        printf("<a href=\"/cgi-bin/fwget.cgi\">Firmware</a>\n");
    else
        printf("<a href=\"/cgi-bin/cfgget.cgi\">Configuration</a>\n");
    printf("</div>\n");
}

/*
 * Warning while a DMX input gets frames back to back: the daemon writes
 * STATUS_PATH (see config.h, rxhealth.h) only while that is happening.
 */
static void emit_rx_warnings(void)
{
    char buf[256], fps[8];
    int fd = open(STATUS_PATH, O_RDONLY, 0), n, port;
    rxh_state_t st;
    char *line;

    if (fd < 0)
        return;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return;
    buf[n] = '\0';
    for (line = buf; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : 0) {
        if (rxh_parse_status_line(line, &port, &st, fps) < 0)
            continue;
        printf("<div class=\"warn\"><b>&#9888; Port %d DMX input: frames arrive too close "
               "together.</b> This input needs at least 2&nbsp;ms between the end of one DMX "
               "frame and the start of the next (with all 512 channels, up to about 40 frames "
               "per second). Frames that arrive closer together are lost. ", port);
        if (st == RXH_HALF)
            printf("The node gets about every other frame now (%s per second); each frame "
                   "it gets is complete. ", fps);
        else
            printf("The node gets no frames now. ");
        printf("Lower the source&rsquo;s DMX frame rate, or lengthen its mark before break, "
               "until this message goes away (within a minute). "
               "<a href=\"https://hubie.github.io/sn110/solutions/"
               "runtime-errors/dmx-input-fast-desk/\">Details</a></div>\n");
    }
}

static void emit_html_form(const node_config_t *cfg)
{
    emit_header(cfg, "Configuration");
    emit_nav("config");
    emit_rx_warnings();

    printf("<form method=\"POST\" action=\"/cgi-bin/cfgpost.cgi\">\n");

    /* Network fieldset */
    printf("<fieldset><legend>Network</legend>\n");

    printf("<div class=\"row\"><label>Hostname</label>"
           "<input type=\"text\" name=\"hostname\" value=\"");
    html_escape(cfg->hostname);
    printf("\" maxlength=\"15\"></div>\n");

    printf("<div class=\"row\"><label>Address Mode</label><div class=\"radio-group\">"
           "<label><input type=\"radio\" name=\"addr_mode\" value=\"dhcp\"%s> DHCP</label>"
           "<label><input type=\"radio\" name=\"addr_mode\" value=\"static\"%s> Static</label>"
           "<label><input type=\"radio\" name=\"addr_mode\" value=\"dhcp_static\"%s> DHCP+Static</label>"
           "</div></div>\n",
           cfg->addr_mode == ADDR_MODE_DHCP ? " checked" : "",
           cfg->addr_mode == ADDR_MODE_STATIC ? " checked" :
               (cfg->addr_mode == ADDR_MODE_SENTINEL ? " checked" : ""),
           cfg->addr_mode == ADDR_MODE_DHCP_STATIC ? " checked" : "");

    printf("<p class=\"note\" id=\"addr_note\">DHCP+Static tries DHCP first, falls back to static IP.</p>\n");

    printf("<div class=\"row\"><label>IP Address</label>"
           "<input type=\"text\" name=\"ipaddr\" id=\"f_ip\" value=\"%u.%u.%u.%u\"></div>\n",
           IP_A(cfg->ip_addr), IP_B(cfg->ip_addr),
           IP_C(cfg->ip_addr), IP_D(cfg->ip_addr));

    printf("<div class=\"row\"><label>Netmask</label>"
           "<input type=\"text\" name=\"netmask\" id=\"f_nm\" value=\"%u.%u.%u.%u\"></div>\n",
           IP_A(cfg->netmask), IP_B(cfg->netmask),
           IP_C(cfg->netmask), IP_D(cfg->netmask));

    printf("<div class=\"row\"><label>Gateway</label>"
           "<input type=\"text\" name=\"gateway\" id=\"f_gw\" value=\"%u.%u.%u.%u\"></div>\n",
           IP_A(cfg->gateway), IP_B(cfg->gateway),
           IP_C(cfg->gateway), IP_D(cfg->gateway));

    printf("</fieldset>\n");

    /* Protocol fieldset */
    printf("<fieldset><legend>Protocol</legend>\n");

    printf("<div class=\"row\"><label>Protocol</label><div class=\"radio-group\">"
           "<label><input type=\"radio\" name=\"protocol\" value=\"sacn\"%s> sACN</label>"
           "<label><input type=\"radio\" name=\"protocol\" value=\"artnet\"%s> Art-Net</label>"
           "<label><input type=\"radio\" name=\"protocol\" value=\"shownet\"%s> ShowNet</label>"
           "</div></div>\n",
           cfg->active_protocol == PROTO_SACN ? " checked" : "",
           cfg->active_protocol == PROTO_ARTNET ? " checked" : "",
           cfg->active_protocol == PROTO_SHOWNET ? " checked" : "");

    printf("<div class=\"row\"><label>DMX Hold (s)</label>"
           "<input type=\"number\" name=\"dmx_hold_time\" value=\"%d\" min=\"0\" max=\"300\"></div>\n",
           cfg->dmx_hold_time);

    printf("</fieldset>\n");

    /* Port 0 fieldset */
    printf("<fieldset><legend>Port 0</legend>\n");

    printf("<div class=\"row\"><label>Mode</label><div class=\"radio-group\">"
           "<label><input type=\"radio\" name=\"port0_mode\" value=\"tx\"%s> TX</label>"
           "<label><input type=\"radio\" name=\"port0_mode\" value=\"rx\"%s> RX</label>"
           "<label><input type=\"radio\" name=\"port0_mode\" value=\"off\"%s> Off</label>"
           "</div></div>\n",
           cfg->ports[0].mode == DMX_MODE_TX ? " checked" : "",
           cfg->ports[0].mode == DMX_MODE_RX ? " checked" : "",
           cfg->ports[0].mode == DMX_MODE_OFF ? " checked" : "");

    printf("<div class=\"row\"><label>Universe</label>"
           "<input type=\"number\" name=\"port0_universe\" value=\"%d\" min=\"1\" max=\"63999\"></div>\n",
           cfg->ports[0].universe);

    printf("<div class=\"row\"><label>Label</label>"
           "<input type=\"text\" name=\"port0_label\" value=\"");
    html_escape(cfg->ports[0].label);
    printf("\" maxlength=\"8\"></div>\n");

    rate_select(0, cfg->ports[0].rate);

    printf("<div class=\"row\"><label>Slot Monitor</label>"
           "<input type=\"number\" name=\"slot_monitor_0\" value=\"%d\" min=\"0\" max=\"512\"></div>\n",
           cfg->dmx_slot_monitor[0]);
    printf("<p class=\"note\">DMX slot to monitor (0 = disabled, 1-512)</p>\n");

    printf("</fieldset>\n");

    /* Port 1 fieldset */
    printf("<fieldset><legend>Port 1</legend>\n");

    printf("<div class=\"row\"><label>Mode</label><div class=\"radio-group\">"
           "<label><input type=\"radio\" name=\"port1_mode\" value=\"tx\"%s> TX</label>"
           "<label><input type=\"radio\" name=\"port1_mode\" value=\"rx\"%s> RX</label>"
           "<label><input type=\"radio\" name=\"port1_mode\" value=\"off\"%s> Off</label>"
           "</div></div>\n",
           cfg->ports[1].mode == DMX_MODE_TX ? " checked" : "",
           cfg->ports[1].mode == DMX_MODE_RX ? " checked" : "",
           cfg->ports[1].mode == DMX_MODE_OFF ? " checked" : "");

    printf("<div class=\"row\"><label>Universe</label>"
           "<input type=\"number\" name=\"port1_universe\" value=\"%d\" min=\"1\" max=\"63999\"></div>\n",
           cfg->ports[1].universe);

    printf("<div class=\"row\"><label>Label</label>"
           "<input type=\"text\" name=\"port1_label\" value=\"");
    html_escape(cfg->ports[1].label);
    printf("\" maxlength=\"8\"></div>\n");

    rate_select(1, cfg->ports[1].rate);

    printf("<div class=\"row\"><label>Slot Monitor</label>"
           "<input type=\"number\" name=\"slot_monitor_1\" value=\"%d\" min=\"0\" max=\"512\"></div>\n",
           cfg->dmx_slot_monitor[1]);
    printf("<p class=\"note\">DMX slot to monitor (0 = disabled, 1-512)</p>\n");

    printf("</fieldset>\n");

    /* LCD fieldset */
    printf("<fieldset><legend>LCD</legend>\n");

    printf("<div class=\"row\"><label>Contrast</label>"
           "<input type=\"number\" name=\"lcd_contrast\" value=\"%d\" min=\"0\" max=\"63\"></div>\n",
           cfg->lcd_contrast);
    printf("<p class=\"note\">0 to 63 (default 32). Try a few values to find "
           "the most readable one for your unit.</p>\n");

    /* "Auto" is not implemented by the LCD driver (it behaves as On), so
     * only Off/On are offered; a stored "auto" is shown as On. */
    printf("<div class=\"row\"><label>Backlight</label><div class=\"radio-group\">"
           "<label><input type=\"radio\" name=\"lcd_backlight\" value=\"off\"%s> Off</label>"
           "<label><input type=\"radio\" name=\"lcd_backlight\" value=\"on\"%s> On</label>"
           "</div></div>\n",
           cfg->lcd_backlight == LCD_BACKLIGHT_OFF ? " checked" : "",
           cfg->lcd_backlight != LCD_BACKLIGHT_OFF ? " checked" : "");

    printf("</fieldset>\n");

    printf("<input type=\"submit\" value=\"Save Configuration\">\n");
    printf("</form>\n");

    /* Inline JS: toggle IP fields based on address mode selection */
    printf("<script>\n");
    printf("(function(){\n");
    printf("var f=[document.getElementById('f_ip'),"
           "document.getElementById('f_nm'),"
           "document.getElementById('f_gw')];\n");
    printf("var note=document.getElementById('addr_note');\n");
    printf("var radios=document.getElementsByName('addr_mode');\n");
    printf("function u(){\n");
    printf("var m='';for(var i=0;i<radios.length;i++){if(radios[i].checked)m=radios[i].value}\n");
    printf("var ro=(m==='dhcp');\n");
    printf("for(var i=0;i<f.length;i++){if(ro){f[i].setAttribute('readonly','readonly')}else{f[i].removeAttribute('readonly')}}\n");
    printf("if(m==='dhcp')note.textContent='IP assigned by DHCP server.';\n");
    printf("else if(m==='dhcp_static')note.textContent='Fallback IP if DHCP fails.';\n");
    printf("else note.textContent='';\n");
    printf("}\n");
    printf("for(var i=0;i<radios.length;i++){radios[i].onchange=u}\n");
    printf("u();\n");
    printf("})();\n");
    printf("</script>\n");

    printf("</body></html>\n");
}

/* ── Firmware management page ─────────────────────────────────────── */

/* Read "#257 Wed Nov 24 16:34:37 GMT 2004" out of /proc/version */
static void read_kernel_build(char *out, int outsize)
{
    char buf[256];
    int fd = open("/proc/version", O_RDONLY, 0);
    int n = 0;
    char *p, *end;

    out[0] = '\0';
    if (fd >= 0) {
        n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
    }
    if (n <= 0)
        return;
    buf[n] = '\0';
    p = strchr(buf, '#');
    if (!p)
        return;
    end = strchr(p, '\n');
    if (end)
        *end = '\0';
    strncpy(out, p, outsize - 1);
    out[outsize - 1] = '\0';
}

static void emit_fw_page(const node_config_t *cfg)
{
    char kernel[96];
    char ip[16];

    read_kernel_build(kernel, sizeof(kernel));
    if (cfg->ip_addr)
        snprintf(ip, sizeof(ip), "%u.%u.%u.%u",
                 IP_A(cfg->ip_addr), IP_B(cfg->ip_addr),
                 IP_C(cfg->ip_addr), IP_D(cfg->ip_addr));
    else
        strncpy(ip, "NODE_IP", sizeof(ip));

    emit_header(cfg, "Firmware");
    emit_nav("firmware");

    printf("<div style=\"max-width:560px;margin:20px auto;padding:0 16px\">\n");

    printf("<fieldset><legend>Firmware</legend>\n");
    printf("<div class=\"row\"><label>Version</label>"
           "<span style=\"flex:1\">sn110dmx v" FW_VERSION "</span></div>\n");
    printf("<div class=\"row\"><label>Build date</label>"
           "<span style=\"flex:1\">" FW_BUILD_DATE "</span></div>\n");
    printf("<div class=\"row\"><label>Kernel</label><span style=\"flex:1\">");
    html_escape(kernel[0] ? kernel : "unknown");
    printf("</span></div>\n");
    printf("</fieldset>\n");

    printf("<fieldset><legend>Installing or updating</legend>\n");
    printf("<p style=\"padding:4px 0;font-size:0.9em;color:#b0b0c0\">"
           "Firmware is installed from a computer on the same network, "
           "using the tools in the sn110 project:</p>\n");
    printf("<pre style=\"padding:8px;background:#11111a;overflow-x:auto\">"
           "make docker-bflt docker-cgi-bflt\n"
           "./tools/install.sh %s</pre>\n", ip);
    printf("<ul style=\"padding:0 0 8px 20px;font-size:0.9em;color:#b0b0c0\">\n");
    printf("<li>The installer first checks that the new image's kernel is "
           "not older than this node's (shown above). An older kernel "
           "would stop the node from booting.</li>\n");
    printf("<li>It then uploads the image and the node writes it to flash and "
           "reboots by itself, in about two minutes.</li>\n");
    printf("<li><strong>Do not power off the node while it installs.</strong></li>\n");
    printf("</ul>\n");
    printf("<p style=\"padding:4px 0;font-size:0.9em;color:#b0b0c0\">"
           "To go back to the original Strand firmware:</p>\n");
    printf("<pre style=\"padding:8px;background:#11111a;overflow-x:auto\">"
           "./tools/restore.sh %s</pre>\n", ip);
    printf("</fieldset>\n");

    printf("<p style=\"text-align:center;padding:8px 0 24px\">"
           "<a href=\"https://github.com/hubie/sn110/releases\" "
           "target=\"_blank\">Check for updates</a></p>\n");
    printf("</div>\n");

    printf("</body></html>\n");
}

/* Create an empty flag file for cfgpost.cgi to test with "if exists" */
static int touch(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT, 0644);
    if (fd < 0)
        return 0;
    close(fd);
    return 1;
}

static int network_changed(const node_config_t *a, const node_config_t *b)
{
    return a->addr_mode != b->addr_mode || a->ip_addr != b->ip_addr ||
           a->netmask != b->netmask || a->gateway != b->gateway;
}

/* Ask the DMX daemon to exit; /etc/rc restarts it within 10 s, and it
 * reads the new config at startup. Called by "cgi_config restart". */
static void restart_daemon(void)
{
    char buf[16];
    int n, pid;
    int fd = open(DAEMON_PID_PATH, O_RDONLY, 0);

    if (fd < 0)
        return;
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0)
        return;
    buf[n] = '\0';
    pid = atoi(buf);
    if (pid > 1)
        kill(pid, SIGTERM);
}

/* ── Main entry point ────────────────────────────────────────────── */

int main(int argc, char **argv)
{
    node_config_t cfg;
    static const uint8_t zero_mac[6] = {0};
    char *method = getenv("REQUEST_METHOD");
    int fw_mode = 0;

    if (!method)
        method = "GET";

    /* "cgi_config restart": stop the DMX daemon so that /etc/rc starts it
     * again with the saved settings. cfgpost.cgi runs this as its LAST step,
     * after it has switched the DMX ports off (dmxtst silentoff) and written
     * the flash. Restarting earlier let the new daemon configure the ports
     * first, and silentoff then left both ports off until the next restart. */
    if (argc > 1 && strcmp(argv[1], "restart") == 0) {
        restart_daemon();
        return 0;
    }

    /* Dispatch: "cgi_config fw" → firmware page */
    if (argc > 1 && strcmp(argv[1], "fw") == 0)
        fw_mode = 1;

    config_load(CONFIG_FILE_PATH, &cfg);

    /* If config file has no MAC, read from network interface */
    if (memcmp(cfg.mac, zero_mac, 6) == 0)
        read_iface_mac(cfg.mac);

    if (fw_mode) {
        emit_fw_page(&cfg);
        return 0;
    }

    /* Config page */
    if (strcmp(method, "POST") == 0) {
        char *cl_str = getenv("CONTENT_LENGTH");
        int content_length = cl_str ? atoi(cl_str) : 0;
        char body[2048];
        int flash_ok = 0;
        int net_changed = 0;
        node_config_t old;

        if (content_length > 0 && content_length < (int)sizeof(body) - 1) {
            int n = read(0, body, content_length);
            body[n > 0 ? n : 0] = '\0';
        } else {
            body[0] = '\0';
        }

        old = cfg;
        parse_formdata(body, &cfg);
        /* cfgpost.cgi runs 'nodecfg put' only if this flag exists:
         * the device shell cannot check the save result or file size. */
        unlink(CONFIG_FLASH_OK_PATH);
        if (config_save(CONFIG_FILE_PATH, &cfg) == 0 &&
            config_fits_flash(CONFIG_FILE_PATH))
            flash_ok = touch(CONFIG_FLASH_OK_PATH);
        config_generate_ifup(IFUP_FILE_PATH, &cfg);
        /* Restarting eth0 interrupts everything on the node, so cfgpost.cgi
         * only does it when the network settings actually changed. */
        unlink(CONFIG_NET_CHANGED_PATH);
        net_changed = network_changed(&old, &cfg);
        if (net_changed)
            touch(CONFIG_NET_CHANGED_PATH);

        emit_header(&cfg, "Saved");
        printf("<meta http-equiv=\"refresh\" content=\"3;url=/cgi-bin/cfgget.cgi\">\n");
        printf("<form style=\"text-align:center;padding-top:40px\">\n");
        printf("<fieldset><legend>Status</legend>\n");
        if (flash_ok)
            printf("<p style=\"padding:16px;font-size:1.1em\">Configuration saved. "
                   "It takes effect in about 10 seconds.</p>\n");
        else
            printf("<p style=\"padding:16px;font-size:1.1em\">Configuration applied, "
                   "but it could not be saved to flash.<br>"
                   "It will be lost at the next reboot.</p>\n");
        if (net_changed)
            printf("<p class=\"note\" style=\"margin-left:0\">Network settings "
                   "changed: the node restarts its network now and may be "
                   "unreachable for up to a minute (longer if it is waiting "
                   "for DHCP).</p>\n");
        else
            printf("<p class=\"note\" style=\"margin-left:0\">Redirecting in 3 seconds...</p>\n");
        printf("</fieldset>\n");
        printf("<p style=\"margin-top:16px\"><a href=\"/cgi-bin/cfgget.cgi\">Back to configuration</a></p>\n");
        printf("</form>\n");
        printf("</body></html>\n");
        /* The daemon is restarted by cfgpost.cgi ("cgi_config restart") once
         * the ports are off and the flash is written; see main() above. */
    } else {
        emit_html_form(&cfg);
    }

    return 0;
}
