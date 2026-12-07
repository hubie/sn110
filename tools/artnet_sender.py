#!/usr/bin/env python3
"""
Art-Net (ArtDmx) test sender for SN110 end-to-end testing.

Usage:
    python3 tools/artnet_sender.py --ip 192.168.1.50 [--port-address N |
        --net N --subnet N --universe N] [--mode MODE] [--fps N]
        [--duration S] [--physical N] [--sync] [--no-sequence]

Modes (same patterns as sacn_sender.py):
    identify - Ch1=255, Ch2=128, Ch3=64, rest=0
    full     - all channels 255
    zero     - all channels 0
    ramp     - every channel ramps 0-255
    chase    - a bright channel moving across 1-10

Art-Net 4 requires ArtDmx to be unicast, so --ip is the node's address.
--sync sends an ArtSync after every frame (the node then buffers ArtDmx
and outputs it on each ArtSync). Two senders with different --physical
values from the same machine count as two merge sources.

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


def artdmx(sequence, physical, port_address, data):
    if len(data) % 2:
        data = data + b'\x00'            # length must be even
    return (b'Art-Net\x00' + struct.pack('<H', 0x5000) + bytes([0, 14, sequence, physical]) +
            struct.pack('<H', port_address & 0x7FFF) + struct.pack('>H', len(data)) + data)


def artsync():
    return b'Art-Net\x00' + struct.pack('<H', 0x5200) + bytes([0, 14, 0, 0])


def pattern(mode, step):
    if mode == 'identify':
        return bytes([255, 128, 64] + [0] * 509)
    if mode == 'full':
        return bytes([255] * 512)
    if mode == 'zero':
        return bytes(512)
    if mode == 'ramp':
        return bytes([step % 256] * 512)
    if mode == 'chase':
        d = [0] * 512
        d[step % 10] = 255
        return bytes(d)
    raise ValueError(mode)


def main():
    p = argparse.ArgumentParser(description='Art-Net ArtDmx test sender for SN110')
    p.add_argument('--ip', required=True, help='node IP (ArtDmx must be unicast)')
    p.add_argument('--port-address', type=int, help='15-bit Port-Address (0-32767)')
    p.add_argument('--net', type=int, default=0)
    p.add_argument('--subnet', type=int, default=0)
    p.add_argument('--universe', type=int, default=0)
    p.add_argument('--mode', default='identify',
                   choices=['identify', 'full', 'zero', 'ramp', 'chase'])
    p.add_argument('--fps', type=float, default=30)
    p.add_argument('--duration', type=float, default=10, help='seconds (0 = forever)')
    p.add_argument('--physical', type=int, default=0)
    p.add_argument('--sync', action='store_true', help='send ArtSync after each frame')
    p.add_argument('--no-sequence', action='store_true', help='send Sequence = 0')
    a = p.parse_args()

    pa = a.port_address if a.port_address is not None else \
        ((a.net & 0x7F) << 8) | ((a.subnet & 0x0F) << 4) | (a.universe & 0x0F)
    print(f"Sending ArtDmx to {a.ip}:{ARTNET_PORT}, Port-Address {pa} "
          f"(Net {pa >> 8 & 0x7F}, Sub-Net {pa >> 4 & 0x0F}, Universe {pa & 0x0F}), "
          f"mode {a.mode}, {a.fps} fps{', with ArtSync' if a.sync else ''}")

    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    seq, step, sent = 0, 0, 0
    end = time.time() + a.duration if a.duration > 0 else None
    try:
        while end is None or time.time() < end:
            if not a.no_sequence:
                seq = seq % 255 + 1                  # 1..255
            s.sendto(artdmx(seq, a.physical, pa, pattern(a.mode, step)), (a.ip, ARTNET_PORT))
            if a.sync:
                s.sendto(artsync(), (a.ip, ARTNET_PORT))
            sent += 1
            step += 1
            time.sleep(1.0 / a.fps)
    except KeyboardInterrupt:
        pass
    print(f"Sent {sent} frames")


if __name__ == '__main__':
    sys.exit(main())
