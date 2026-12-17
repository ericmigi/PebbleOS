/* SPDX-License-Identifier: Apache-2.0 */

// The ROM trampoline already set the stack and enabled both caches.
.section .x4_entry,"ax"
.global x4_entry
x4_entry:
    call4 x4_select
    movi a2, 0x42
    slli a2, a2, 8
    addi a2, a2, 2
    slli a2, a2, 16
    jx a2

.section .x4_marker,"ax"
.global x4_payload
x4_payload:
    j Reset_Handler
    .byte 0
    .ascii "PBLX4OTA0001"
    .incbin RESOURCE_PACK, 0, 12
    .zero 20
