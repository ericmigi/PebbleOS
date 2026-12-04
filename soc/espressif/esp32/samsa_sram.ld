/* SPDX-License-Identifier: Apache-2.0 */

MEMORY
{
    /* Leave the low and high ROM-reserved ranges in this bank untouched. */
    SAMSA_ARENA (rw) : ORIGIN = 0x3ffe0440, LENGTH = 0x3ae0
    SAMSA_SCRATCH (rw) : ORIGIN = 0x3fffd000, LENGTH = 0x3000
}

SECTIONS
{
    .samsa_arena (NOLOAD) : ALIGN(16) {
        __samsa_arena_start = .;
        *samsa_runtime.c.obj(.bss.s_app_arena)
        __samsa_arena_end = .;
    } > SAMSA_ARENA

    .samsa_scratch (NOLOAD) : ALIGN(16) {
        __samsa_scratch_start = .;
        *samsa_runtime.c.obj(.bss.s_app_scratch)
        __samsa_scratch_end = .;
    } > SAMSA_SCRATCH
}
ASSERT(__APP_RAM_end__ <= ORIGIN(SAMSA_SCRATCH), "ESP32 process memory overlaps Samsa scratch");
ASSERT(SIZEOF(.samsa_arena) == CONFIG_SAMSA_APP_ARENA_SIZE, "ESP32 Samsa arena size");
ASSERT(SIZEOF(.samsa_scratch) == CONFIG_SAMSA_APP_SCRATCH_SIZE, "ESP32 Samsa scratch size");
