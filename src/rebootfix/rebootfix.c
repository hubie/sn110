/*
 * rebootfix - repair the reboot hang in the RUNNING kernel, in RAM only.
 *
 * Strand's kernels wait for the watchdog reset in hard_reset_now(), a `b .`
 * loop in SDRAM. If the watchdog resets the chip during an SDRAM burst, the
 * SDRAM goes on driving the data bus and the node hangs until it is switched
 * off and on (docs/solutions/runtime-errors/reboot-hang-sdram-burst.md).
 * make_chk.py repairs this in the images it builds (tools/kernel_fix.py,
 * fix_reset), but the first install from Strand's firmware ends with a reboot
 * by Strand's own, unrepaired kernel: in testing, 2 of 2 such reboots hung.
 *
 * install.sh runs this program on the node over telnet before it starts the
 * flash. It makes the same change as fix_reset, in the kernel's code in RAM
 * (the node has no MMU, so a process can write it): hard_reset_now() then
 * turns interrupts off and waits in the bootloader's delay loop in flash.
 * Nothing in flash changes, and the change is gone after the reboot.
 *
 * Checks before anything is written (as fix_reset):
 *   - the bootloader delay loop is at flash 0x1000100C (backup bank);
 *   - the kernel code holds exactly one copy of hard_reset_now().
 * Prints one line: "rebootfix: fixed at 0x....", "rebootfix: already fixed",
 * "rebootfix: not found" or "rebootfix: no flash loop".
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>

/* Keep in step with tools/kernel_fix.py */
#define FLASH_LOOP  0x1000100CUL    /* bootloader delay loop, backup bank */
#define KERNEL_LO   0x00001000UL    /* search range: the kernel's code */
#define KERNEL_HI   0x000C0000UL

typedef volatile unsigned long reg;

static int match(unsigned long at, const unsigned long *w)
{
    return ((reg *)at)[0] == w[0] && ((reg *)at)[1] == w[1] &&
           ((reg *)at)[2] == w[2] && ((reg *)at)[3] == w[3];
}

int main(void)
{
    /* Built at run time, on the stack, so the program's own data never
       matches the search. */
    unsigned long old[4], new[4], loop0, loop1, at, hit = 0;
    int n_old = 0, n_new = 0, i;

    old[0] = 0xE1A0C00D;    /* mov ip, sp */
    old[1] = 0xE92DD800;    /* push {fp, ip, lr, pc} */
    old[2] = 0xE24CB004;    /* sub fp, ip, #4 */
    old[3] = 0xEAFFFFFE;    /* b . */
    new[0] = 0xE321F0D3;    /* msr cpsr_c, #0xD3   (SVC, IRQ and FIQ off) */
    new[1] = 0xE3E01102;    /* mvn r1, #0x80000000 */
    new[2] = 0xE51FF004;    /* ldr pc, [pc, #-4] */
    new[3] = FLASH_LOOP;
    loop0 = 0xE2511001;     /* subs r1, r1, #1 */
    loop1 = 0xAAFFFFFD;     /* bge .-4 */

    if (((reg *)FLASH_LOOP)[0] != loop0 || ((reg *)FLASH_LOOP)[1] != loop1) {
        printf("rebootfix: no flash loop\n");
        return 1;
    }
    for (at = KERNEL_LO; at < KERNEL_HI; at += 4) {
        if (match(at, old)) { n_old++; hit = at; }
        else if (match(at, new)) n_new++;
    }
    if (n_old == 0) {
        printf(n_new == 1 ? "rebootfix: already fixed\n" : "rebootfix: not found\n");
        return n_new == 1 ? 0 : 1;
    }
    if (n_old != 1) {
        printf("rebootfix: not found\n");
        return 1;
    }
    /* Nothing runs hard_reset_now() until a reboot, so the order of the
       writes does not matter (no cache: the CPU sees the new code at once). */
    for (i = 0; i < 4; i++)
        ((reg *)hit)[i] = new[i];
    if (!match(hit, new)) {
        printf("rebootfix: write did not stick at 0x%x\n", (unsigned)hit);
        return 1;
    }
    printf("rebootfix: fixed at 0x%x\n", (unsigned)hit);
    return 0;
}
