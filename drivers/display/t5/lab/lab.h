// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "keys.h"
bool t5_lab_init(void);
bool t5_lab_input(gt911_frame_t frame);
int t5_lab_tab(void);
void t5_lab_select(int index);
bool t5_lab_tick(void);
bool t5_lab_wash(void);
unsigned t5_lab_render(uint32_t *bits);
bool t5_input(gt911_frame_t frame);
bool t5_button(bool home, bool pressed);
int t5_lab_phase(void);
int t5_lab_scrub(void);
void t5_lab_drive(int step, int gate, uint32_t *black, uint32_t *white);

const int8_t *t5_noise(void);
