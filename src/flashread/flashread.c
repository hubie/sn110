/*
 * flashread - read-only CGI that streams one firmware bank from flash.
 *
 * Used by tools/fetch_device_base.py to get the base firmware image from a
 * node without JTAG: the tool uploads this program to the node's RAM
 * filesystem, downloads
 *
 *     http://<node>/cgi-bin/flashread.cgi?bank=5      main bank (or bank=3, backup)
 *     http://<node>/cgi-bin/flashread.cgi?all         the whole 4 MB flash
 *     http://<node>/cgi-bin/flashread.cgi?check       check the flash mapping
 *
 * and removes the program again. FTP cannot do this itself: the node's FTP
 * server refuses device files ("not a plain file"), and the RAM filesystem
 * has too little free space for a copy of a bank.
 *
 * Nothing is ever written: the program only reads. (Intel flash also only
 * programs or erases after a command sequence is written to it.)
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
#include <fcntl.h>

long lseek(int fd, long offset, int whence);   /* syscalls.S */

#define BANK_SIZE   0x1E0000    /* 1,966,080 bytes: blk3 and blk5 */
#define FLASH_BASE  0x10000000  /* the kernel's flash mapping */
#define BACKUP_BANK (FLASH_BASE + 0x000000)    /* blk3 */
#define MAIN_BANK   (FLASH_BASE + 0x200000)    /* blk5 */
#define FLASH_SIZE  0x400000    /* 4 MB: TE28F320C3-B */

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

/* ?check compares SAMPLE bytes read through the kernel's block devices with
 * the mapped flash at the address this program assumes. A board with a
 * different flash layout fails the check, and the tools then stop before
 * reading anything large. The samples are small, so they add almost nothing
 * to the buffer cache. */
#define SAMPLE 256
static const struct { const char *dev; long dev_off; long flash_off; } checks[] = {
    { "/dev/blk2", 0x000000, 0x000000 },
    { "/dev/blk2", 0x0F0000, 0x0F0000 },
    { "/dev/blk2", 0x1E0000, 0x1E0000 },
    { "/dev/blk2", 0x200000, 0x200000 },
    { "/dev/blk2", 0x2F0000, 0x2F0000 },
    { "/dev/blk2", 0x3E0000, 0x3E0000 },
    { "/dev/blk2", 0x3FFF00, 0x3FFF00 },
    { "/dev/blk3", 0x000000, 0x000000 },
    { "/dev/blk3", 0x1DFF00, 0x1DFF00 },
    { "/dev/blk5", 0x000000, 0x200000 },
    { "/dev/blk5", 0x1DFF00, 0x3DFF00 },
    { "/dev/blk6", 0x000000, 0x3E0000 },
};

static void hex(char *p, unsigned long v)
{
    int i;
    for (i = 5; i >= 0; i--) {
        p[i] = "0123456789abcdef"[v & 15];
        v >>= 4;
    }
}

static int check_mapping(void)
{
    static unsigned char a[SAMPLE];
    unsigned int i, k;
    int bad = 0;

    out("Content-Type: text/plain\r\n\r\n");
    for (k = 0; k < sizeof(checks) / sizeof(checks[0]); k++) {
        const volatile unsigned char *m =
            (const volatile unsigned char *)(FLASH_BASE + checks[k].flash_off);
        char line[] = "/dev/blkN @ 0x000000 = flash 0x000000: ";
        int fd = open(checks[k].dev, O_RDONLY, 0);
        int n = -1, same = 0;
        if (fd >= 0) {
            if (lseek(fd, checks[k].dev_off, 0) == checks[k].dev_off)
                n = read(fd, a, SAMPLE);
            close(fd);
        }
        if (n == SAMPLE) {
            same = 1;
            for (i = 0; i < SAMPLE; i++)
                if (a[i] != m[i])
                    same = 0;
        }
        line[8] = checks[k].dev[8];
        hex(line + 14, checks[k].dev_off);
        hex(line + 31, checks[k].flash_off);
        out(line);
        out(n != SAMPLE ? "READ FAILED\n" : same ? "same\n" : "DIFFERENT\n");
        if (n != SAMPLE || !same)
            bad = 1;
    }
    out(bad ? "MAPPING MISMATCH\n" : "MAPPING OK\n");
    return 0;
}

static int stream(const volatile unsigned char *src, long size, const char *length)
{
    static char buf[4096];
    long done = 0;

    out("Content-Type: application/octet-stream\r\nContent-Length: ");
    out(length);
    out("\r\n\r\n");
    while (done < size) {
        int n = size - done < (long)sizeof(buf) ? (int)(size - done) : (int)sizeof(buf);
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

int main(void)
{
    const char *q = getenv("QUERY_STRING");

    if (q && strcmp(q, "bank=3") == 0)
        return stream((const volatile unsigned char *)BACKUP_BANK, BANK_SIZE, "1966080");
    if (q && strcmp(q, "bank=5") == 0)
        return stream((const volatile unsigned char *)MAIN_BANK, BANK_SIZE, "1966080");
    if (q && strcmp(q, "all") == 0)
        return stream((const volatile unsigned char *)FLASH_BASE, FLASH_SIZE, "4194304");
    if (q && strcmp(q, "check") == 0)
        return check_mapping();
    fail("400 Bad Request", "use ?bank=3, ?bank=5, ?all or ?check");
    return 0;
}
