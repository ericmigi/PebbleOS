/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include "ssd2677_frame.h"

#include <pbl/drivers/display/ssd1677.h>

int ssd2677_probe(const struct pbl_display_ssd1677 *epd);
void ssd2677_submit(const struct pbl_display_ssd1677 *epd, const struct pbl_display_buffer *buf);
