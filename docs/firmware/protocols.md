# Protocol Stack

The firmware implements sACN (E1.31) and Art-Net 4. ShowNet support is planned
but not yet started. Only one protocol is active at a time, selected in the
configuration.

## Protocols

| Protocol | Module | Transport | Port | Status |
|----------|--------|-----------|------|--------|
| **sACN (E1.31)** | `src/sacn/` | UDP multicast | 5568 | Implemented |
| **Art-Net 4** | `src/artnet/` | UDP unicast (polls broadcast) | 6454 | Implemented |
| **ShowNet** | `src/shownet/` | UDP broadcast | 2501 | Planned |

### sACN (E1.31) -- ANSI E1.31-2018

Streaming Architecture for Control Networks. The primary protocol, used by
ETC Eos, QLC+, and most modern lighting systems.

- **Multicast range**: `239.255.{high}.{low}` where universe = `(high << 8) | low`
- **Universe range**: 1-63999
- **Sequence**: 0-255, wrapping
- [E1.31-2018 Standard](https://tsp.esta.org/tsp/documents/published_docs.php)

### Art-Net 4

Widely used DMX-over-IP protocol by Artistic Licence.
Art-Net™ Designed by and Copyright Artistic Licence.

- **Addressing**: each port has a 15-bit Port-Address (0–32767) made of
  Net (7 bits) / Sub-Net (4 bits) / Universe (4 bits). The web page shows the
  breakdown, for example `21` = Net 0, Sub-Net 1, Universe 5. Port-Address 0
  is valid. The Art-Net address is a separate setting from the sACN universe,
  so switching protocol keeps both patches.
- **Discovery**: the node answers ArtPoll with one ArtPollReply per active
  port (BindIndex 1 and 2), unicast to the poller. Targeted polls get replies
  only for ports in the requested range. The reply carries the interface IP
  and MAC, so DHCP addresses are reported correctly.
- **Output ports (network → DMX)**: ArtDmx for the port's address is output.
  Two sources (a source is IP + Physical) are merged HTP; a third source is
  ignored. A source that stops is held in the merge for 10 s. Out-of-order
  packets are dropped per source using the sequence number (0 disables this).
- **ArtSync**: after the first ArtSync, ArtDmx is buffered and output on the
  next ArtSync. The node goes back to immediate output 4 s after the last
  ArtSync. ArtSync is ignored while merging or when it comes from a different
  IP than the latest ArtDmx.
- **Input ports (DMX → network)**: Art-Net 4 does not allow broadcast ArtDmx.
  While an input port is configured, the node sends an ArtPoll to the subnet
  broadcast address every 3 s. Devices whose ArtPollReply lists the port's
  address as an output become subscribers, and the node unicasts ArtDmx to
  them on change, with a keep-alive every 900 ms. Subscribers that stop
  replying are dropped after 10 s. With no subscribers, nothing is sent.
- **Not implemented**: ArtAddress (remote programming), LTP merge, RDM,
  timecode, ArtNzs, and sACN + Art-Net at the same time.
- **OEM code**: `ARTNET_OEM_CODE` in `artnet.h` is a placeholder (`0x00FF`)
  until a code is registered with Artistic Licence.
- [Art-Net 4 Specification](https://art-net.org.uk/resources/art-net-specification/)

Test tools: `tools/artnet_sender.py` (ArtDmx, optional ArtSync),
`tools/artnet_poll.py` (discovery, decodes replies) and
`tools/artnet_receiver.py` (subscribes to an address and prints ArtDmx from
input ports).

### ShowNet (Strand Proprietary)

Legacy protocol used by Strand 300/500 series consoles and ShowNet nodes.
Included for backward compatibility with existing Strand installations.

- **Encoding**: Run-Length Encoding (RLE) for DMX data
- [PyShowNet](https://github.com/nickvsnetworking/PyShowNet)
- [ShowNet Reverse Engineering](https://nickvsnetworking.com/reverse-engineering-dead-protocols-strand-shownet/)
- [Open Lighting Wiki](https://wiki.openlighting.org/index.php/Shownet)

## Source Timeout

All protocols share a common source timeout of **2500 ms** (`SOURCE_TIMEOUT_MS`
in `common.h`). When no packets are received for this duration, the source is
considered lost and the firmware enters hold mode (maintaining last DMX values
for the configured hold time) or zeros the output.

## Implementation Pattern

Each protocol module follows the same interface pattern:

1. **`init()`** -- Create and bind UDP socket, join multicast group if needed
2. **Socket polling** -- The main loop reads the protocol's non-blocking socket
   each cycle (`select()` does not work for UDP on this kernel). Art-Net drains
   up to 32 packets per cycle.
3. **Packet processing** -- Parse incoming packets, extract DMX data into
   `dmx_frame_t`
4. **TX support** -- DMX input data is sent as sACN (`sacn_tx`) or as unicast
   ArtDmx to subscribers (`artnet_subs`)
