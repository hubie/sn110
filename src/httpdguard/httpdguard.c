/*
 * httpdguard.c — keep Strand's web server below its open-file limit
 * (see httpdguard.h)
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#include "httpdguard.h"

static size_t put_uint(char *p, unsigned v)
{
    char tmp[12];
    size_t n = 0, i;

    do {
        tmp[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    for (i = 0; i < n; i++)
        p[i] = tmp[n - 1 - i];
    return n;
}

int httpd_fd_probe_path(char *out, size_t size, const char *pid_text, int fd)
{
    static const char pre[] = "/proc/", mid[] = "/fd/";
    unsigned pid = 0;
    int digits = 0;
    size_t len = 0, i;

    while (*pid_text == ' ' || *pid_text == '\t')
        pid_text++;
    while (*pid_text >= '0' && *pid_text <= '9' && digits < 6) {
        pid = pid * 10 + (unsigned)(*pid_text++ - '0');
        digits++;
    }
    if (!digits || pid <= 1 || (*pid_text >= '0' && *pid_text <= '9') || fd < 0)
        return -1;
    /* "/proc/" + 6 digits + "/fd/" + 10 digits + NUL */
    if (size < sizeof(pre) - 1 + 6 + sizeof(mid) - 1 + 10 + 1)
        return -1;
    for (i = 0; pre[i]; i++)
        out[len++] = pre[i];
    len += put_uint(out + len, pid);
    for (i = 0; mid[i]; i++)
        out[len++] = mid[i];
    len += put_uint(out + len, (unsigned)fd);
    out[len] = '\0';
    return (int)pid;
}
