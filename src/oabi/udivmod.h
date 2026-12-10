/*
 * 32-bit integer division for the ARM7TDMI (ARMv4T), without CLZ.
 *
 * The ARM7TDMI has no divide instruction, so gcc calls libgcc helpers
 * (__aeabi_uidiv, __divsi3, ...) for a division it cannot turn into a
 * multiply. With -Os that includes divisions by constants such as 60.
 * The libgcc of our toolchain is built for ARMv5T: its helpers use CLZ,
 * which the ARM7TDMI does not have. When a division reaches that code
 * (the divisor is not a power of two and the dividend is larger than the
 * divisor), the CPU takes an undefined-instruction exception and Strand's
 * kernel stops with "1,4:OUI" on the LCD.
 *
 * minilib.c defines the helpers with this shift-and-subtract loop, so the
 * linker never takes them from libgcc. This header has no ARM-only code, so
 * the host tests check it against the compiler's own / and %.
 *
 * Copyright (c) 2026 SN110 Open Firmware Contributors
 * SPDX-License-Identifier: MIT
 */

#ifndef SN110_UDIVMOD_H
#define SN110_UDIVMOD_H

/* Unsigned n / d; *rem = n % d. Division by zero gives 0, remainder n. */
static inline unsigned int sn110_udivmod(unsigned int n, unsigned int d,
                                         unsigned int *rem)
{
    unsigned int q = 0, bit = 1;

    if (d == 0) {
        *rem = n;
        return 0;
    }
    while (d < n && !(d & 0x80000000u)) {
        d <<= 1;
        bit <<= 1;
    }
    while (bit) {
        if (n >= d) {
            n -= d;
            q |= bit;
        }
        d >>= 1;
        bit >>= 1;
    }
    *rem = n;
    return q;
}

/* Signed n / d, truncated toward zero as in C; *rem has the sign of n. */
static inline int sn110_idivmod(int n, int d, int *rem)
{
    unsigned int un = n < 0 ? 0u - (unsigned int)n : (unsigned int)n;
    unsigned int ud = d < 0 ? 0u - (unsigned int)d : (unsigned int)d;
    unsigned int ur, uq = sn110_udivmod(un, ud, &ur);

    *rem = n < 0 ? (int)(0u - ur) : (int)ur;
    return (n < 0) != (d < 0) ? (int)(0u - uq) : (int)uq;
}

#endif /* SN110_UDIVMOD_H */
