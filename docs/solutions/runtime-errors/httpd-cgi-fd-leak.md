---
title: "Node stops answering after about 125 settings-page loads: Strand's web server leaks open files (and memory)"
category: runtime-errors
date: 2026-12-11
tags:
  - sn110
  - httpd
  - cgi
  - file-descriptors
  - hang
  - soak-test
component: Strand httpd (patched by tools/httpd_fix.py)
severity: high
symptoms:
  - "After some time in use the node stops answering on the network, ping included. Only a power cycle brings it back"
  - "In an 8-hour soak that loaded the settings page once a minute, the node hung every 2 hours (after 118 to 125 page loads)"
  - "Loading the settings page repeatedly takes the node down after exactly 124 loads"
root_cause: "To run a CGI, Strand's /sbin/httpd saves its stdin and stdout with dup(), and restores them after the fork with dup2(), but never closes the saved copies: two files are left open per CGI request. A process can have 256 open files. httpd starts with 6, so request 125 needs a file it cannot get, and the node stops answering."
---

# Node stops answering after about 125 settings-page loads

## Symptoms

- The node stops answering on the network, ping included. The LCD keeps its
  last text. Only a power cycle brings it back.
- In an overnight soak (port 1's DMX output cabled to port 2's input at 40
  frames/s, settings page and `/proc` read once a minute) the node hung at 02:47, 04:56 and 07:05:
  each time about 2 hours after the checks started.

## What it is not

Each of these ran past the point where the soak hung, with no hang:

| Test | Result |
|---|---|
| Node idle (no DMX traffic, ping only) for 2.5 h | still up at 8357 s |
| DMX traffic, ping only (no telnet, no web), 2.5 h | still up at 8407 s |
| 200 UDP socket open/close + MAC ioctl (as the CGI does) | fine |
| 300 reads of `/proc/version` (as the CGI does) | fine |
| The CGI run 200 times from the shell (no web server) | fine |
| 200 loads of the static `/index.html` | fine |

| Test | Result |
|---|---|
| Traffic + telnet + web check every few seconds | hung after 124 checks |
| Traffic + settings page only, every few seconds | hung after 124 loads |

So the time does not matter, and neither does our CGI's own work: the
count of CGI requests through Strand's `httpd` does.

## Root cause

`/sbin/httpd` leaks two file descriptors per CGI request. On a freshly
started httpd:

```
ls /proc/<httpd pid>/fd     →  0 1 2 3 4 5
after 5 CGI requests        →  0 1 2 3 4 5 7 8 9 ... 16
after 20 CGI requests       →  0 1 2 3 4 5 7 8 9 ... 46
```

The disassembly of httpd (the same 16032-byte program in Strand v2.6.11
and v2.10.5) shows why. To run a CGI, the server process itself does this:

```
saved_in = dup(0);  saved_out = dup(1);     two new descriptors
close(0); close(1);
dup2(conn, 0); dup2(conn, 1);               stdin/stdout = the connection
pid = fork();
child:  close(saved_in); close(saved_out); execl(script); exit(2);
parent: dup2(saved_in, 0); dup2(saved_out, 1);
        fclose(conn);                       saved_in, saved_out never closed
```

A process can have 256 open files. With 6 open at the start and 2 more per
request, request 125 is the first that cannot get its descriptors
(6 + 2 × 125 = 256). Then the whole node stops answering. JTAG snapshots of
the stuck node show the CPU in the kernel's timer code (`run_timer_list`,
`add_timer`, the LCD refresh timer); we did not find out why running out of
files in httpd stops the kernel's network processing. Static pages do not
leak, because only the CGI code path uses `dup`.

The settings page, the save page and the firmware page are all CGIs.
Strand's own pages are CGIs run by the same `httpd`, so Strand's firmware
has the same fault.

## Fix

`tools/httpd_fix.py` rewrites that block of httpd while the firmware image
is built (`make_chk.py` does it for every image). The child now points its
own stdin and stdout at the connection after the fork, which is the usual
way to start a CGI. The server never changes its own descriptors 0 and 1,
so there is nothing to save, restore or leak:

```
strcpy(buf, script);
pid = fork();
child:  dup2(conn, 0); dup2(conn, 1); execl(buf, buf, 0); exit(2);
parent: fclose(conn);
```

The new code is 21 instructions and fits in the space of the old block (41
instructions). It calls the same functions the old code called. The fix
checks the exact original instructions first; with any other httpd it does
nothing and `make_chk.py` prints a warning.

## A second leak: memory

With the file leak fixed, a second leak showed: httpd grew by about 0.4 KB
per CGI request (`ps` showed 40K → 55K after 40 loads, on stock httpd too;
static pages do not grow it). Stock httpd never got far enough for it to
matter, because the file leak stopped the node first.

Before the fork, httpd calls `setenv()` for `QUERY_STRING`,
`REQUEST_METHOD`, `CONTENT_LENGTH` and `CONTENT_TYPE`. The `setenv()` in
its C library takes the old `NAME=value` string out of the environment
without freeing it. Moving the calls into the child does not help: on this
kernel `fork()` shares the parent's memory until `exec`, like `vfork`.

`tools/httpd_fix.py` also fixes this. Where `setenv()` takes a replaced
entry out, it now calls three new instructions (in unused padding at
`0x2b34`) that free the old string first. `free()` here is
`munmap(p - 4)`; for a pointer that `malloc()` did not return, the kernel
only prints a message and returns an error.

## Testing

With port 1's DMX output cabled to port 2's input:

- Settings saves work, and the saved settings are unchanged.
- With the file fix only: after 300 settings-page loads, httpd still had
  the descriptors it started with (stock httpd hangs the node at 124).
- With both fixes: 1000 settings-page loads, 2 a second for 14 minutes.
  None failed, httpd stayed at 40K the whole time, and free memory stayed
  at 6548–6552 kB after the first 100 loads.

## How to check a node

```
cat /var/run/httpd.pid
ls /proc/<that pid>/fd
```

With the fix, the list does not grow when you load the settings page.

## Notes for testing

- **JTAG halts are not harmless on this board.** Halting the CPU for more
  than about a second reset the node into the bootloader, or hung it a
  minute later. Take a single short snapshot (`halt`, read a few registers,
  `resume`), not repeated halts, and do not keep the CPU halted.
- Every boot starts the clock at the same time (2000-01-07 00:00), so a
  hang at a fixed uptime can look like a time-based bug. Count events too,
  not only time.
