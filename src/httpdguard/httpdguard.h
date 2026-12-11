/*
 * httpdguard.h — keep Strand's web server below its open-file limit
 *
 * Strand's /sbin/httpd leaks two file descriptors on every CGI request
 * (they stay open in httpd after the request ends). A process on this
 * kernel can have 256 open files: after about 125 CGI requests httpd runs
 * out, and the whole node stops answering until it is power cycled
 * (docs/solutions/runtime-errors/httpd-cgi-fd-leak.md).
 *
 * Once a second the daemon checks whether httpd has a file open at
 * descriptor HTTPD_FD_LIMIT and, if so, stops it with SIGTERM. /etc/rc
 * starts a new httpd (measured: serving again in about 2 s; at most the
 * 10 s of the rc loop) with only its usual six descriptors open.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef SN110_HTTPDGUARD_H
#define SN110_HTTPDGUARD_H

#include <stddef.h>

#define HTTPD_PID_PATH  "/var/run/httpd.pid"
/* httpd starts with fds 0-5 open and leaks 2 per CGI request: fd 200 is
 * open after about 97 requests, well before the 256 limit (~125 requests). */
#define HTTPD_FD_LIMIT  200

/*
 * Build "/proc/<pid>/fd/<fd>" from the text of httpd's pid file.
 * Returns the pid (> 1), or -1 if the text holds no usable pid or out is
 * too small.
 */
int httpd_fd_probe_path(char *out, size_t size, const char *pid_text, int fd);

#endif /* SN110_HTTPDGUARD_H */
