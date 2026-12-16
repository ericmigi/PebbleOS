/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <pbl/drivers/display/ssd1677.h>

#define SSD2677_PLANE (800U * 480U / 8U)

int ssd2677_probe(const struct pbl_display_ssd1677 *epd);
int ssd2677_present(const struct pbl_display_ssd1677 *epd);
