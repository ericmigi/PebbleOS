/* SPDX-License-Identifier: Apache-2.0 */

.section .text, "ax"
.global esp32_boot_start
esp32_boot_start:
    j 1f
    .balign 4
    .literal_position
1:
    movi a2, 0x0004002f
    wsr a2, ps
    movi a2, 0
    wsr a2, windowbase
    rsync
    movi a2, 1
    wsr a2, windowstart
    rsync
    movi a1, 0x3ffdc000

    /* Cache_Read_Disable, Cache_Flush, then separate instruction and data maps. */
    movi a10, 0
    movi a8, 0x40009ab8
    callx8 a8
    movi a10, 0
    movi a8, 0x40009a14
    callx8 a8

    /* SPIParamCfg needs the flash cache disabled. Preserve the detected JEDEC ID. */
    movi a10, 0x3ffae270
    l32i a10, a10, 0
    movi a11, 0x400000
    movi a12, 0x10000
    movi a13, 0x1000
    movi a14, 0x100
    movi a15, 0xffff
    movi a8, 0x40063238
    callx8 a8

    movi a10, 0
    movi a11, 0
    movi a12, 0x3f400000
    movi a13, 0
    movi a14, 64
    movi a15, 64
    movi a8, 0x400095e0
    callx8 a8

    movi a10, 0
    movi a11, 0
    movi a12, 0x400d0000
    movi a13, 0
    movi a14, 64
    movi a15, 32
    movi a8, 0x400095e0
    callx8 a8

    /* Unmask PRO_CPU DROM0 (bit 4) and IRAM0 (bit 0, the XIP instruction bus). */
    movi a2, 0x3ff00044
    l32i a3, a2, 0
    movi a4, -18
    and a3, a3, a4
    s32i a3, a2, 0

    movi a10, 0
    movi a8, 0x40009a84
    callx8 a8
    memw
    isync
    movi a2, 0x400d2000
    jx a2
