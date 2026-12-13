# Field Testing

Thank you for testing SN110 Open Firmware. This page tells you what to
expect, what to check and what to send us.

!!! warning "Early test firmware"
    Do not use it on a show-critical rig yet. Test it first in a rehearsal,
    a workshop or on a spare universe. Keep a way to go back: see
    [Going back](#going-back).

## What has been tested

On two Strand SN110 units (both shipped with Strand v2.10.7 in the main bank
and v2.10.5 in the backup bank):

- Install and restore over the network, with no tools or cables.
- sACN (E1.31) in, DMX out on both ports, at 40 frames per second, with no
  transmit errors.
- DMX in on one port (from the other port through a cable), sACN out. All
  512 slots arrive correctly.
- About 80 ms from sACN in, through DMX out and DMX in, back to sACN out.
- 25 minutes under heavy load with no fault, on both Strand kernels.
- Software reboots (from the web page or after a settings save): no hangs
  in 41 reboots. Strand's own kernel hangs in about 2 of 5.
- The web settings page, the LCD and settings that survive a power cut.

## What has not been tested yet

- Real lighting consoles. So far the tests used the sACN sender in
  `tools/sacn_sender.py`.
  Multicast from a console, and more than one source on a universe, are the
  most useful things to try.
- Real fixtures and dimmers, and a DMX analyzer. If a fixture flickers,
  ignores the signal or behaves strangely, tell us.
- DMX input from desks other than an ETC Element. With an Element (tested
  2026-12-09), "Slow" and "Fast" give every frame. At "Maximum" the desk
  sends frames back to back: Strand's firmware gets no input at all, and the
  open firmware gets about every other frame
  ([details](../solutions/runtime-errors/dmx-input-fast-desk.md)). As ETC
  [advises](https://support.etcconnect.com/ETC/Getting_Started_with_ETC_and_FAQ/Problems_with_Strand_SN110_node_receiving_DMX),
  use a speed below the maximum for SN110 inputs. What the input needs: at
  least 2 ms between frames, which with all 512 channels is up to about 40
  frames per second.
- Running for days or weeks without a restart.
- SN110 units with other Strand versions. The installer tells you which
  version your unit has.

## Before you install

1. Read [SAFETY.md](https://github.com/hubie/sn110/blob/main/SAFETY.md).
2. Make a backup of the node. It only reads, and it saves a copy of
   everything in flash:

    ```bash
    python3 tools/dump_node.py <node-ip>
    ```

3. Note the Strand version. The installer shows it on its plan screen
   ("replacing: Strand firmware v2.10.x").

## Install

Follow the [installation guide](deploying.md). Two things to know:

- After the installer says "Flash update triggered", wait 3 minutes. If the
  node does not come back, switch it off and on again. This is safe. (The
  reboot at the end of the first install still runs Strand's kernel, which
  can hang on a reboot. Later reboots run the open firmware's kernel, which
  fixes this.)
- If the node stops responding during the upload (this can happen once, on
  Strand's original firmware), switch it off and on, and run the installer
  again.

## What to check

- **Output:** fades and chases look smooth, with no steps or flicker.
- **Input:** a desk on a DMX input port appears in your sACN software.
- **Settings:** change a setting in the web page, save it, and check that
  DMX still works afterwards.
- **Power cut:** switch the node off and on. It must come back with your
  settings, and DMX must work.
- **Network:** unplug the network cable for a minute, then plug it back in.
  Outputs hold their last look for the hold time you set, then go to zero,
  and recover when data comes back.
- **Long run:** leave it running with a console connected, as long as you
  can.

## What to send us

Open an issue at
[github.com/hubie/sn110/issues](https://github.com/hubie/sn110/issues) with:

- The Strand version your unit had (from the installer's plan screen).
- Your console or software, its version, and whether it sends multicast or
  unicast.
- The fixtures, dimmers or other DMX devices you used.
- What worked, and what did not. If something went wrong: what you did just
  before, and what the LCD and the LEDs showed.
- If the node stopped responding: how long it had been running, and what
  it was doing.

If your unit has a Strand version we have not seen, the backup from
`dump_node.py` helps a lot. Please ask in the issue before you share it: it
contains Strand's firmware, which we cannot put in the repository.

## Going back

```bash
./tools/restore.sh <node-ip>
```

This puts back the Strand firmware the node had before (see
[Going Back to Strand's Firmware](deploying.md#going-back-to-strands-firmware)).
Your settings stay as they are.
