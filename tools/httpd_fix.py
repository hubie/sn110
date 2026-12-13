"""Fix two leaks in Strand's web server (/sbin/httpd); the first hangs the node.

Both are in the code that runs a CGI (the settings, save and firmware pages).
Strand's httpd is the same 16032-byte program in v2.6.11 and v2.10.5.

1. Files. To run a CGI, httpd does this in the server process itself:

    saved_in  = dup(0);  saved_out = dup(1);
    close(0); close(1);
    dup2(conn, 0); dup2(conn, 1);
    pid = fork();
    if (pid == 0) { close(saved_in); close(saved_out); execl(script); exit(2); }
    dup2(saved_in, 0); dup2(saved_out, 1);      <- saved_in/saved_out never closed
    fclose(conn);

   So every CGI request leaves two more files open in httpd. A process can
   have 256; httpd starts with 6, so request 125 fails and the node stops
   answering (see docs/solutions/runtime-errors/httpd-cgi-fd-leak.md).

   The fix rewrites that block so the child points its own stdin/stdout at
   the connection after the fork, which is the usual way to start a CGI. The
   server never changes its own 0 and 1, so there is nothing to save, restore
   or leak:

    strcpy(buf, script);
    pid = fork();
    if (pid == 0) { dup2(conn, 0); dup2(conn, 1); execl(buf, buf, 0); exit(2); }
    fclose(conn);

   The new code fits in the space of the old block; the rest of the old
   block is no longer reached.

2. Memory. Before the fork, httpd calls setenv() for QUERY_STRING,
   REQUEST_METHOD, CONTENT_LENGTH and CONTENT_TYPE. Its C library's setenv()
   takes the old "NAME=value" string out of the environment without freeing
   it, so every CGI request loses about 400 bytes. (Moving the setenv calls
   into the child does not help: on this kernel fork() shares the parent's
   memory until exec, like vfork.)

   The fix frees the old string when setenv() replaces it. The loop that
   takes the entry out starts with "b 0x1518"; that becomes a call to three
   instructions in unused padding at 0x2b34: load the old pointer, step r4
   back one entry (the loop's next instruction steps it forward again), and
   tail-call free(). free() is munmap(p - 4); for a pointer that malloc()
   did not return, the kernel only prints a message and returns an error.
   free() and its error path change only r0-r3, so setenv's registers are
   kept.

The new instructions were assembled with arm-linux-gnueabi-as. The program
has no relocations, and every call is pc-relative, so nothing else changes.

Only the user's own Strand image is changed, while the firmware image is
built. Nothing from Strand is stored in this repository.

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import struct

HTTPD_SIZE = 16032
BLOCK = 0x7CC                       # file offset == address (text starts at 0x40)

# The original block, 0x7cc..0x86f (41 instructions), as Strand built it.
ORIGINAL = [
    0xE3A00000, 0xEB000936, 0xE1A05000, 0xE3A00001,  # r5 = dup(0); r7 = dup(1)
    0xEB000933, 0xE1A07000, 0xE5964014, 0xE3A00000,
    0xEB00090B, 0xE3A00001, 0xEB000909, 0xE1A00004,  # close(0); close(1)
    0xE3A01000, 0xEB00092E, 0xE1A00004, 0xE3A01001,  # dup2(conn, 0); dup2(conn, 1)
    0xEB00092B, 0xE1A0000D, 0xE1A01008, 0xEB00081F,  # strcpy(buf, script)
    0xEB0008C7, 0xE2504000, 0x1A000009, 0xE1A00005,  # fork
    0xEB0008FB, 0xE1A00007, 0xEB0008F9, 0xE1A0000D,  # child: close(r5); close(r7)
    0xE1A02004, 0xE1A01000, 0xEB00037B, 0xE3A00002,  # execl; exit(2)
    0xEB0002C7, 0xE3A01000, 0xE1A00005, 0xEB000918,  # parent: dup2(r5, 0)
    0xE1A00007, 0xE3A01001, 0xEB000915, 0xE1A00006,  # dup2(r7, 1)
    0xEB00059C,                                      # fclose(conn)
]

# The replacement, placed at 0x7cc.
FIXED = [
    0xE1A0000D,  # 7cc  mov   r0, sp
    0xE1A01008,  # 7d0  mov   r1, r8
    0xEB000830,  # 7d4  bl    0x289c        strcpy(buf, script)
    0xEB0008D8,  # 7d8  bl    0x2b40        fork
    0xE2504000,  # 7dc  subs  r4, r0, #0
    0x1A00000B,  # 7e0  bne   0x814         parent
    0xE5960014,  # 7e4  ldr   r0, [r6, #20] child: connection fd
    0xE3A01000,  # 7e8  mov   r1, #0
    0xEB000933,  # 7ec  bl    0x2cc0        dup2(conn, 0)
    0xE5960014,  # 7f0  ldr   r0, [r6, #20]
    0xE3A01001,  # 7f4  mov   r1, #1
    0xEB000930,  # 7f8  bl    0x2cc0        dup2(conn, 1)
    0xE1A0000D,  # 7fc  mov   r0, sp
    0xE1A02004,  # 800  mov   r2, r4        (0)
    0xE1A01000,  # 804  mov   r1, r0
    0xEB00038A,  # 808  bl    0x1638        execl(buf, buf, 0)
    0xE3A00002,  # 80c  mov   r0, #2
    0xEB0002D6,  # 810  bl    0x1370        exit(2)
    0xE1A00006,  # 814  mov   r0, r6        parent:
    0xEB0005B1,  # 818  bl    0x1ee4        fclose(conn)
    0xEA000013,  # 81c  b     0x870         function epilogue
]


# setenv(): the start of the loop that takes a replaced entry out.
ENV_CALL = 0x1510
ENV_CALL_ORIGINAL = [0xEA000000]     # b     0x1518
ENV_CALL_FIXED = [0xEB000587]        # bl    0x2b34
ENV_CAVE = 0x2B34                    # zero padding before the fork() wrapper
ENV_CAVE_ORIGINAL = [0, 0, 0]
ENV_CAVE_FIXED = [
    0xE5940000,  # 2b34  ldr   r0, [r4]      the string being replaced
    0xE2444004,  # 2b38  sub   r4, r4, #4    (0x1514 adds 4 again)
    0xEA00017A,  # 2b3c  b     0x312c        free(); returns to 0x1514
]

# (name, offset, original words, fixed words)
PATCHES = [
    ('CGI file leak', BLOCK, ORIGINAL, FIXED),
    ('setenv memory leak', ENV_CAVE, ENV_CAVE_ORIGINAL, ENV_CAVE_FIXED),
    ('setenv memory leak', ENV_CALL, ENV_CALL_ORIGINAL, ENV_CALL_FIXED),
]


def _words(data, off, n):
    return list(struct.unpack_from('<%dI' % n, data, off))


def fix_httpd_cgi_leak(data):
    """Return (new_data, status). status is 'fixed', 'already fixed' or why not.

    Every patch site must hold either Strand's original code or the fix;
    otherwise nothing is changed.
    """
    data = bytes(data)
    if len(data) != HTTPD_SIZE or data[:4] != b'bFLT':
        return data, f'not the known httpd ({len(data)} bytes)'
    todo = []
    for name, off, orig, fixed in PATCHES:
        have = _words(data, off, max(len(orig), len(fixed)))
        if have[:len(fixed)] == fixed:
            continue
        if have[:len(orig)] != orig:
            return data, f'{name}: code does not match the known httpd'
        todo.append((off, fixed))
    if not todo:
        return data, 'already fixed'
    out = bytearray(data)
    for off, fixed in todo:
        struct.pack_into('<%dI' % len(fixed), out, off, *fixed)
    return bytes(out), 'fixed'


if __name__ == '__main__':
    import argparse
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('input', help="Strand's /sbin/httpd")
    p.add_argument('output')
    a = p.parse_args()
    with open(a.input, 'rb') as f:
        new, status = fix_httpd_cgi_leak(f.read())
    print(status)
    if status in ('fixed', 'already fixed'):
        with open(a.output, 'wb') as f:
            f.write(new)
    else:
        raise SystemExit(1)
