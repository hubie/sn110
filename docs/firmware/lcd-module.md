# LCD Module

The LCD module (`src/lcd/`) drives the SN110's 96x32 pixel display. It is split
into two layers: display logic (`lcd.c`) and hardware access (`lcd_hw.c`).

## Architecture

```
main.c                    lcd.c                     lcd_hw.c
  |                         |                          |
  | lcd_state_t snapshot    | Format 4 lines of text   | ioctl cmd 7
  +------------------------>| Mode selection           | Change detection
                            | Carousel timer           | /dev/lcd0
                            +------------------------->|
```

The main loop populates an `lcd_state_t` snapshot each tick and passes it to
`lcd_update()`. The LCD module owns no network or DMX state -- it only reads
the snapshot.

## Display Modes

The display operates in one of four context-aware modes:

### BOOT

Shown for the first few seconds after startup.

```
+----------------+
|   sn110dmx     |
|   v0.3.0       |
|   Open-source  |
|   DMX gateway  |
+----------------+
```

### DHCP

Shown while waiting for DHCP lease assignment (`addr_mode` is DHCP or
DHCP+Static, and no IP assigned yet).

```
+----------------+
|SN110      DHCP.|  <- dots animate
|00E001:00ECFD   |  <- MAC address
|                |
|                |
+----------------+
```

### NORMAL

Primary operating mode. Shows hostname, IP/MAC carousel, and per-port status.

```
+----------------+
|SN110           |  <- hostname (Line 1; the IP address if no hostname)
|192.168.2.231   |  <- IP address (Line 2, alternates with MAC)
|↓U1     ↑U2     |  <- direction and universe: left half port 1, right half port 2
|LIVE    LIVE    |  <- status of each port
+----------------+
```

↓ means DMX output (from the network to the port), ↑ means DMX input.

**Line 2 carousel**: Alternates between IP address and MAC address every 10
seconds.

**Port status values**:

| Display | Meaning |
|---------|---------|
| `LIVE` | Actively receiving/transmitting data |
| `HLD 4:59` | Output port: source lost, holding the last values (countdown) |
| `SRC LOST` / `SRC OK` | Output port: shown for 2 s when its source stops or comes back |
| `IDLE` | No data, no hold active |
| `FAST!` | Input port: the desk sends frames back to back (alternates with `LIVE`, see below) |
| (blank) | Port off in the configuration |

#### Input warning: frames back to back

A desk at its fastest DMX speed (ETC "Maximum") sends frames back to back.
The node then gets only about every other frame
([why](../solutions/runtime-errors/dmx-input-fast-desk.md)). While that
happens, the input's status alternates between `LIVE` and `FAST!`, and for 4
seconds of every 20 the display shows:

```
+----------------+
|Port 2 DMX in:  |
|desk too fast:  |
|only 19.5 fps   |  <- frames per second the node gets now
|Lower DMX speed |
+----------------+
```

The settings web page shows the same warning at the top. The daemon checks
once a second (`src/rxhealth/`): the port's receive interrupts far outnumber
its receive-DMA interrupts in `/proc/interrupts` (about 440 to 1, against 1 to
1 at a normal speed). The warning appears after 3 seconds of this, and goes
away after 30 seconds without it. On a kernel without the driver fix the
input gets no frames at all; the third line then says `no frames get in`.

### LINK_DOWN

Same layout as NORMAL, but Line 2 shows "LINK DOWN" instead of the IP/MAC
carousel. Triggered when Ethernet link is not detected.

```
+----------------+
|SN110           |
|  LINK DOWN     |
|u001 TX  IDLE   |
|u002 RX  IDLE   |
+----------------+
```

## Mode Transitions

```mermaid
stateDiagram-v2
    [*] --> BOOT: lcd_init()
    BOOT --> DHCP: timeout + addr_mode=DHCP + no IP
    BOOT --> NORMAL: timeout + has IP
    BOOT --> LINK_DOWN: timeout + no link
    DHCP --> NORMAL: IP acquired
    DHCP --> LINK_DOWN: link lost
    NORMAL --> LINK_DOWN: link lost
    LINK_DOWN --> NORMAL: link restored + has IP
    LINK_DOWN --> DHCP: link restored + no IP
```

## Line Change Detection

The hardware layer (`lcd_hw.c`) maintains a cache of previously written lines.
Before sending an ioctl to the LCD device, it compares the new line content
against the cache using `memcmp()`. If the line hasn't changed, the write is
skipped entirely.

This avoids 3-4 unnecessary open-ioctl-close cycles per tick in steady state,
since most display lines don't change every second.

## Hardware Interface

The hardware layer uses ioctl cmd 7 (`0x40306C07`) for all line updates. Each
write follows the open-ioctl-close pattern:

```c
int fd = open("/dev/lcd0", O_RDWR, 0);
ioctl(fd, LCD_CMD7, buf);  /* 48-byte buffer: col, row, text */
close(fd);
```

For details on the LCD hardware interface, see
[LCD Display](../hardware/lcd-display.md).

## Key Types

### lcd_state_t

```c
typedef struct {
    char     hostname[16];
    uint32_t ip_addr;           /* host byte order, 0 = unassigned */
    uint8_t  mac[6];
    uint8_t  addr_mode;         /* ADDR_MODE_* */
    int      link_up;           /* 1 = Ethernet link active */

    struct {
        int      mode;          /* DMX_MODE_OFF / TX / RX */
        uint16_t universe;      /* 1-based */
        int      live;          /* 1 = actively sending/receiving */
        int      held;          /* 1 = source lost, holding values */
        uint32_t hold_remaining_ms;
    } port[LCD_PORT_COUNT];
} lcd_state_t;
```

### Public API

| Function | Purpose |
|----------|---------|
| `lcd_init(contrast, backlight)` | Clear display, set contrast/backlight, show boot splash |
| `lcd_update(state)` | Update display based on state snapshot (call once per second) |
| `lcd_shutdown()` | Clear screen and turn off backlight |
