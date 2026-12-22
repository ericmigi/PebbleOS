// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
void t5_demo_show(bool show);
bool t5_demo_active(void);

enum t5_quality {
  T5_MONO,
  T5_FAST,
  T5_AUTO
};
enum t5_quality t5_grey_mode(void);
void t5_set_grey_mode(enum t5_quality mode);
void t5_refresh(void);
