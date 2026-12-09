#!/usr/bin/env python3
"""
Art-Net discovery: send an ArtPoll and decode every ArtPollReply.

Usage:
    python3 tools/artnet_poll.py [--ip ADDRESS] [--wait SECONDS]
        [--target-bottom N --target-top N]

--ip is where the ArtPoll goes: a directed broadcast such as
192.168.1.255 (default 255.255.255.255) or a node's own IP. Replies are
unicast back to this machine on UDP port 6454, so nothing else on this
machine may be using that port.

Art-Net(TM) Designed by and Copyright Artistic Licence.

Copyright (c) 2026 SN110 Open Firmware Contributors
SPDX-License-Identifier: MIT
"""

import argparse
import socket
import struct
import sys
import time

ARTNET_PORT = 6454


def artpoll(target=None):
    flags = 0
    top = bottom = 0
    if target:
        flags |= 0x20
        bottom, top = target
    return (b'Art-Net\x00' + struct.pack('<H', 0x2000) + bytes([0, 14, flags, 0]) +
            struct.pack('>HH', top, bottom) + bytes(4))


def cstr(b):
    return b.split(b'\x00', 1)[0].decode('latin1')


def decode_reply(pkt):
    if len(pkt) < 207 or pkt[:8] != b'Art-Net\x00' or struct.unpack('<H', pkt[8:10])[0] != 0x2100:
        return None
    pkt = pkt + bytes(max(0, 239 - len(pkt)))
    net, sub = pkt[18] & 0x7F, pkt[19] & 0x0F
    ports = []
    for i in range(4):
        t = pkt[174 + i]
        if t & 0x80:
            pa = (net << 8) | (sub << 4) | (pkt[190 + i] & 0x0F)
            g = pkt[182 + i]
            flags = [n for bit, n in ((0x80, 'data'), (0x08, 'merging'), (0x02, 'LTP')) if g & bit]
            ports.append(f"OUT {pa} ({net}:{sub}:{pa & 0xF}) [{', '.join(flags) or 'idle'}]")
        if t & 0x40:
            pa = (net << 8) | (sub << 4) | (pkt[186 + i] & 0x0F)
            ports.append(f"IN  {pa} ({net}:{sub}:{pa & 0xF}) "
                         f"[{'data' if pkt[178 + i] & 0x80 else 'idle'}]")
    return {
        'ip': '.'.join(str(x) for x in pkt[10:14]),
        'port': struct.unpack('<H', pkt[14:16])[0],
        'version': f"{pkt[16]}.{pkt[17]}",
        'oem': f"0x{pkt[20]:02X}{pkt[21]:02X}",
        'short': cstr(pkt[26:44]),
        'long': cstr(pkt[44:108]),
        'report': cstr(pkt[108:172]),
        'ports': ports,
        'style': pkt[200],
        'mac': ':'.join(f"{x:02X}" for x in pkt[201:207]),
        'bind': pkt[211],
        'status2': pkt[212],
    }


def main():
    p = argparse.ArgumentParser(description='Art-Net ArtPoll / ArtPollReply decoder')
    p.add_argument('--ip', default='255.255.255.255', help='where to send the ArtPoll')
    p.add_argument('--wait', type=float, default=3.0, help='seconds to collect replies')
    p.add_argument('--target-bottom', type=int)
    p.add_argument('--target-top', type=int)
    a = p.parse_args()

    target = None
    if a.target_bottom is not None or a.target_top is not None:
        target = (a.target_bottom or 0, a.target_top if a.target_top is not None else 32767)

    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.bind(('', ARTNET_PORT))
    s.settimeout(0.2)
    s.sendto(artpoll(target), (a.ip, ARTNET_PORT))
    print(f"ArtPoll sent to {a.ip}{f' (targeted {target[0]}-{target[1]})' if target else ''}; "
          f"waiting {a.wait}s for replies...\n")

    count = 0
    end = time.time() + a.wait
    while time.time() < end:
        try:
            pkt, src = s.recvfrom(1024)
        except socket.timeout:
            continue
        r = decode_reply(pkt)
        if not r:
            continue
        count += 1
        print(f"{r['ip']} (from {src[0]})  bind {r['bind']}  \"{r['short']}\"  MAC {r['mac']}")
        print(f"   long:   {r['long']}")
        print(f"   report: {r['report']}")
        print(f"   fw {r['version']}  OEM {r['oem']}  style {r['style']}  port 0x{r['port']:04X}  "
              f"status2 0x{r['status2']:02X}")
        for port in r['ports'] or ['(no ports)']:
            print(f"   {port}")
    print(f"\n{count} repl{'y' if count == 1 else 'ies'}")
    return 0 if count else 1


if __name__ == '__main__':
    sys.exit(main())
