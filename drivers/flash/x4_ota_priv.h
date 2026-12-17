/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stddef.h>
#include <stdint.h>

// All addresses are physical flash offsets, including when slot B runs at A's virtual address.
bool pbl_flash_x4_ota_remapped(uint32_t addr, size_t len);
bool pbl_flash_x4_ota_protected(uint32_t addr, size_t len);
