/*
 * Configuration file parser
 *
 * Reads and writes the 220node.cfg configuration format used by the SN110.
 * Extends the format with new protocol-related settings while maintaining
 * backward compatibility with the original Strand nodecfg tool.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef SN110_CONFIG_H
#define SN110_CONFIG_H

#include "../common.h"

#define CONFIG_FILE_PATH    "/etc/220node.cfg"
#define CONFIG_FLASH_OK_PATH "/tmp/cfgsave.ok"
#define CONFIG_NET_CHANGED_PATH "/tmp/cfgnet.chg"
/* Live status from the daemon for the web page (RAM only; absent = nothing to report).
 * One line per DMX input port that gets frames back to back:
 * "port<N>_rx=half <frames/s>" or "port<N>_rx=none 0" (N = 1 or 2, as on the web page). */
#define STATUS_PATH "/tmp/sn110status"
#define DAEMON_PID_PATH     "/var/run/lxnetdmx.pid"
#define IFUP_FILE_PATH      "/etc/ifup-eth0"
#define CONFIG_MAX_LINE     256
#define CONFIG_MAX_FILE     4096
/* Largest config we pass to 'nodecfg put'. A full config is ~900 bytes;
 * this only guards against runaway growth. */
#define CONFIG_FLASH_MAX_SIZE 2048

/*
 * Load node configuration from file.
 * Returns 0 on success, -1 on error.
 */
int config_load(const char *path, node_config_t *config);

/*
 * Save node configuration to file.
 * Preserves comments and unknown fields.
 * Returns 0 on success, -1 on error.
 */
int config_save(const char *path, const node_config_t *config);

/*
 * Returns 1 if the config file at path exists and is small enough to save
 * to flash with 'nodecfg put', 0 otherwise.
 */
int config_fits_flash(const char *path);

/*
 * Initialize configuration with defaults.
 */
void config_defaults(node_config_t *config);

/*
 * Generate /etc/ifup-eth0 script from configuration.
 * Static IP writes ifconfig + route; DHCP writes pump.
 * Returns 0 on success, -1 on error.
 */
int config_generate_ifup(const char *path, const node_config_t *config);

/*
 * Parsing helpers — also used by CGI form parser.
 */
uint32_t parse_ip(const char *str);
int parse_mode(const char *str);
int parse_protocol(const char *str);
int parse_addr_mode(const char *str);
int parse_backlight(const char *str);
/* DMX output rate: "max", or frames per second (0 or >= DMX_RATE_MAX → 0 = max) */
int parse_rate(const char *str);
const char *backlight_name(int mode);

#endif /* SN110_CONFIG_H */
