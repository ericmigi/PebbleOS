/*
 * SPDX-FileCopyrightText: 2026 Core Devices LLC
 * SPDX-License-Identifier: Apache-2.0
 */

/* Radio library IRAM sections, including libphy.a .phyiram. */
        *(.iram1.literal .iram1.literal.* .iram1 .iram1.*)
        *(.phyiram.*.literal .phyiram .phyiram.*)
