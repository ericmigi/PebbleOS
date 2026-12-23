// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "keys.h"
bool t5_lab_init(void);
bool t5_lab_input(gt911_frame_t frame);
int t5_lab_tab(void);
void t5_lab_select(int index);
bool t5_lab_tick(void);
bool t5_lab_wash(void);
bool t5_lab_render(uint32_t *bits, uint8_t *pulses);
struct pbl_shell;
void t5_lab_report(const struct pbl_shell *sh);
bool t5_input(gt911_frame_t frame);
bool t5_button(bool home, bool pressed);
int t5_lab_phase(void);
int t5_lab_scrub(void);
// The grey waveform's pixels to drive in a scan: 512 pixels from y=192 at each gate
extern const uint8_t *t5_lab_commands;
static inline void t5_lab_phase_row(int step, int gate, const uint32_t **black,
                                    const uint32_t **white) {
  *black = (const uint32_t *)(t5_lab_commands + step * 2 * 34560 + gate * 64);
  *white = *black + 34560 / 4;
}

const int8_t *t5_noise(void);
