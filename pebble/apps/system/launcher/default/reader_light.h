/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#ifdef CONFIG_PLATFORM_XTEINKX4PRO
#include <applib/ui/layer.h>

GRect reader_light_target(int width);
// A negative level represents an off light.
void reader_light_draw(Layer *layer, GContext *ctx, int light_level);
#endif
