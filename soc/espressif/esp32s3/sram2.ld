/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

/* The half of SRAM2 that a 32 KiB data cache leaves free. Not cleared at boot. */
MEMORY
{
    SRAM2 (rw) : ORIGIN = 0x3fcf0000, LENGTH = 0x8000
}

SECTIONS
{
    .sram2 (NOLOAD) : ALIGN(16) {
        *(.sram2 .sram2.*)
    } > SRAM2
}
