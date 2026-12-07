/*
 * flashread - read-only CGI that streams one firmware bank from flash.
 *
 * Used by tools/fetch_device_base.py to get the base firmware image from a
 * node without JTAG: the tool uploads this program to the node's RAM
 * filesystem, downloads
 *
 *     http://<node>/cgi-bin/flashread.cgi?bank=5      (or bank=3)
 *
 * and removes the program again. FTP cannot do this itself: the node's FTP
 * server refuses device files ("not a plain file"), and the RAM filesystem
 * has too little free space for a copy of a bank.
 *
 * Only /dev/blk3 (backup bank) and /dev/blk5 (main bank) can be read, and
 * the device is opened O_RDONLY. Nothing is ever written.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#define BANK_SIZE 0x1E0000      /* 1,966,080 bytes: blk3 and blk5 */

static void out(const char *s)
{
    write(1, s, strlen(s));
}

static void fail(const char *status, const char *msg)
{
    out("Status: ");
    out(status);
    out("\r\nContent-Type: text/plain\r\n\r\n");
    out(msg);
    out("\n");
    exit(0);
}

int main(void)
{
    static char buf[4096];
    const char *q = getenv("QUERY_STRING");
    const char *dev;
    long left = BANK_SIZE;
    int fd;

    if (q && strcmp(q, "bank=3") == 0)
        dev = "/dev/blk3";
    else if (q && strcmp(q, "bank=5") == 0)
        dev = "/dev/blk5";
    else
        fail("400 Bad Request", "use ?bank=3 or ?bank=5");

    fd = open(dev, O_RDONLY, 0);
    if (fd < 0)
        fail("500 Internal Server Error", "cannot open the flash bank");

    out("Content-Type: application/octet-stream\r\n"
        "Content-Length: 1966080\r\n\r\n");

    while (left > 0) {
        int want = left < (long)sizeof(buf) ? (int)left : (int)sizeof(buf);
        int n = read(fd, buf, want);
        int off = 0;
        if (n <= 0)
            break;              /* short read: the client sees a short body */
        while (off < n) {
            int w = write(1, buf + off, n - off);
            if (w <= 0) {
                close(fd);
                return 1;
            }
            off += w;
        }
        left -= n;
    }
    close(fd);
    return 0;
}
