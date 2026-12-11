---
title: "Node stops answering after about 125 settings-page loads: Strand's web server leaks open files"
category: runtime-errors
date: 2026-12-11
tags:
  - sn110
  - httpd
  - cgi
  - file-descriptors
  - hang
  - soak-test
component: sn110dmx daemon, Strand httpd
severity: high
symptoms:
  - "After some time in use the node stops answering on the network, ping included. Only a power cycle brings it back"
  - "In an 8-hour soak that loaded the settings page once a minute, the node hung every 2 hours (after 118 to 125 page loads)"
  - "Loading the settings page repeatedly takes the node down after exactly 124 loads"
root_cause: "Strand's /sbin/httpd keeps two file descriptors open after every CGI request. A process can have 256 open files. httpd starts with 6, so request 125 needs a file it cannot get, and the node stops answering."
---

# Node stops answering after about 125 settings-page loads

## Symptoms

- The node stops answering on the network, ping included. The LCD keeps its
  last text. Only a power cycle brings it back.
- In the overnight soak (DMX loopback at 40 frames/s, settings page and
  `/proc` read once a minute) the node hung at 02:47, 04:56 and 07:05:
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

`/sbin/httpd` leaks two file descriptors per CGI request: it keeps a
read-write and a read-only descriptor open after the request ends. On a
freshly started httpd:

```
ls /proc/<httpd pid>/fd     →  0 1 2 3 4 5
after 5 CGI requests        →  0 1 2 3 4 5 7 8 9 ... 16
after 20 CGI requests       →  0 1 2 3 4 5 7 8 9 ... 46
```

A process can have 256 open files. With 6 open at the start and 2 more per
request, request 125 is the first that cannot get its descriptors
(6 + 2 × 125 = 256). Then the whole node stops answering. JTAG snapshots of
the stuck node show the CPU in the kernel's timer code (`run_timer_list`,
`add_timer`, the LCD refresh timer); we did not find out why running out of
files in httpd stops the kernel's network processing. Static pages do not
leak.

The settings page, the save page and the firmware page are all CGIs.
Strand's own firmware uses the same `httpd`, so it is probably affected
too (not tested).

## Fix

`sn110dmx` checks httpd once a second (`src/httpdguard/`). When httpd has
a file open at descriptor 200 (after about 97 CGI requests), the daemon
stops it with SIGTERM. `/etc/rc` starts a new `httpd`, which starts with
its usual six descriptors. Measured: the new httpd serves pages again
within about 2 s.

The daemon logs:

```
[sn110dmx] httpd has 200+ files open (it leaks 2 per CGI request): restarting it
```

## How to check a node

```
cat /var/run/httpd.pid
ls /proc/<that pid>/fd
```

With the fix, the list never goes past 200.

## Notes for testing

- **JTAG halts are not harmless on this board.** Halting the CPU for more
  than about a second reset the node into the bootloader, or hung it a
  minute later. Take a single short snapshot (`halt`, read a few registers,
  `resume`), not repeated halts, and do not keep the CPU halted.
- Every boot starts the clock at the same time (2000-01-07 00:00), so a
  hang at a fixed uptime can look like a time-based bug. Count events too,
  not only time.
