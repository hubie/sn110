#!/usr/bin/env python3
"""
Art-Net receiver that subscribes to a universe, for testing the SN110's
DMX inputs.

Usage:
    python3 tools/artnet_receiver.py --port-address N [--duration S]

Art-Net 4 nodes only send DMX input to "subscribers": devices whose
ArtPollReply lists the Port-Address. This tool answers the node's ArtPoll
with an ArtPollReply listing --port-address as an output, then prints the
ArtDmx it receives (rate, sequence, first channels). It binds UDP port
6454, so nothing else on this machine may be using it.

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


def local_ip_towards(ip):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect((ip, ARTNET_PORT))
        return s.getsockname()[0]
    finally:
        s.close()


def poll_reply(my_ip, port_address):
    pkt = bytearray(239)
    pkt[0:8] = b'Art-Net\x00'
    pkt[8:10] = struct.pack('<H', 0x2100)
    pkt[10:14] = socket.inet_aton(my_ip)
    pkt[14:16] = struct.pack('<H', ARTNET_PORT)
    pkt[18] = (port_address >> 8) & 0x7F            # NetSwitch
    pkt[19] = (port_address >> 4) & 0x0F            # SubSwitch
    pkt[20:22] = b'\x00\xFF'                        # OEM placeholder
    pkt[26:26 + 15] = b'artnet_receiver'
    pkt[44:44 + 26] = b'SN110 test receiver (sub.)'
    pkt[173] = 1                                    # NumPortsLo
    pkt[174] = 0x80                                 # an output port: subscribes
    pkt[190] = port_address & 0x0F                  # SwOut
    pkt[200] = 0x01                                 # StController
    pkt[212] = 0x08                                 # 15-bit Port-Address
    return bytes(pkt)


def main():
    p = argparse.ArgumentParser(description='Subscribe to an Art-Net universe and print ArtDmx')
    p.add_argument('--port-address', type=int, required=True)
    p.add_argument('--duration', type=float, default=30, help='seconds (0 = forever)')
    a = p.parse_args()

    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(('', ARTNET_PORT))
    s.settimeout(0.5)
    print(f"Subscribed to Port-Address {a.port_address}; answering ArtPolls, "
          f"printing ArtDmx (Ctrl-C to stop)")

    end = time.time() + a.duration if a.duration > 0 else None
    frames, last_print, last_seq = 0, time.time(), None
    try:
        while end is None or time.time() < end:
            try:
                pkt, src = s.recvfrom(1024)
            except socket.timeout:
                continue
            if pkt[:8] != b'Art-Net\x00' or len(pkt) < 10:
                continue
            op = struct.unpack('<H', pkt[8:10])[0]
            if op == 0x2000:                            # ArtPoll → reply (unicast)
                my_ip = local_ip_towards(src[0])
                s.sendto(poll_reply(my_ip, a.port_address), (src[0], ARTNET_PORT))
                print(f"  ArtPoll from {src[0]} → replied as {my_ip}")
            elif op == 0x5000 and len(pkt) >= 18:
                pa = struct.unpack('<H', pkt[14:16])[0] & 0x7FFF
                length = struct.unpack('>H', pkt[16:18])[0]
                data = pkt[18:18 + length]
                frames += 1
                last_seq = pkt[12]
                now = time.time()
                if now - last_print >= 1.0:
                    print(f"  ArtDmx from {src[0]} PA {pa} phys {pkt[13]} seq {last_seq} "
                          f"len {length} ch1-3 {list(data[:3])}  ({frames / (now - last_print):.1f}/s)")
                    frames, last_print = 0, now
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == '__main__':
    sys.exit(main())
