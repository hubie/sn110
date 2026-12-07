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
 * Only the backup bank (blk3) and the main bank (blk5) can be read. Nothing
 * is ever written.
 *
 * The banks are read straight from the memory-mapped flash (the node has no
 * MMU: flash is at 0x10000000 in every process's address space), not
 * through /dev/blk3 or /dev/blk5. Reading the block devices puts each 1.9 MB
 * bank into the kernel's buffer cache, which stays there. With both banks
 * cached, a 14 MB node runs short of memory ("Cannot allocate memory",
 * dropped FTP connections), and once a cached block came back overwritten
 * with what looked like a stack frame (2026-12-07). Direct reads leave the
 * kernel's memory alone.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BANK_SIZE   0x1E0000    /* 1,966,080 bytes: blk3 and blk5 */
#define FLASH_BASE  0x10000000  /* the kernel's flash mapping */
#define BACKUP_BANK (FLASH_BASE + 0x000000)    /* blk3 */
#define MAIN_BANK   (FLASH_BASE + 0x200000)    /* blk5 */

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
    const volatile unsigned char *src;
    long done = 0;

    if (q && strcmp(q, "bank=3") == 0)
        src = (const volatile unsigned char *)BACKUP_BANK;
    else if (q && strcmp(q, "bank=5") == 0)
        src = (const volatile unsigned char *)MAIN_BANK;
    else
        fail("400 Bad Request", "use ?bank=3 or ?bank=5");

    out("Content-Type: application/octet-stream\r\n"
        "Content-Length: 1966080\r\n\r\n");

    while (done < BANK_SIZE) {
        int n = BANK_SIZE - done < (long)sizeof(buf) ? (int)(BANK_SIZE - done)
                                                    : (int)sizeof(buf);
        int i, off = 0;
        /* Copy into RAM first: write() then only ever sees our own buffer */
        for (i = 0; i < n; i++)
            buf[i] = src[done + i];
        while (off < n) {
            int w = write(1, buf + off, n - off);
            if (w <= 0)
                return 1;
            off += w;
        }
        done += n;
    }
    return 0;
}
