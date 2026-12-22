// Compile this file alone so assertions can inspect the renderer's private model.
#include "../../drivers/display/t5/lab/keys.c"

#include <assert.h>

static uint8_t page[3 * FB_BYTES];
static int64_t now = 1500000;
static void frame(int count, int x, int y, int x2, int y2) {
  gt911_frame_t f = {.ts_us = now, .count = count, .pts = {{0, x, y}, {1, x2, y2}}};
  keys_input(&f);
  keys_render(page, now, false);
  now += 50000;
}
static void tap(int x, int y) {
  frame(1, x, y, 0, 0);
  frame(0, 0, 0, 0, 0);
}
int main(void) {
  keys_init(page + 2 * FB_BYTES);
  keys_render(page, now, true);
  frame(1, 287, 618, 0, 0);
  frame(2, 287, 618, 358, 548);
  frame(0, 0, 0, 0, 0);
  assert(!strcmp(state.text, "Hi"));
  tap(442, 449);
  assert(state.chat_count == 2 && !strcmp(state.chat[1].text, "Hi") && !state.text_len);
  tap(45, 752);
  assert(state.page == 1);
  tap(29, 548);
  assert(!strcmp(state.text, "1"));
  tap(442, 688);
  assert(!state.text_len);
  tap(45, 752);
  assert(state.page == 0);
  for (int j = 0; j < 6; j++)
    tap(52 + j * 47, 618);
  frame(1, 442, 688, 0, 0);
  now += 500000;
  assert(keys_tick(now));
  assert(state.text_len == 4);
  keys_cancel();
  now += 500000;
  keys_tick(now);
  assert(state.text_len == 4);
  keys_clear(now);
  assert(!state.text_len);
  keys_clear(now);
  assert(state.chat_count == 1);
  // No release between two stable positions separated by several keys.
  frame(1, 29, 548, 0, 0);
  frame(1, 30, 550, 0, 0);
  now -= 40000;
  frame(1, 287, 618, 0, 0);
  frame(0, 0, 0, 0, 0);
  assert(!strcmp(state.text, "Qh"));
  keys_clear(now);
  // One stray lift sample across a boundary must not retarget a key.
  frame(1, 46, 548, 0, 0);
  frame(1, 66, 548, 0, 0);
  frame(0, 0, 0, 0, 0);
  assert(!strcmp(state.text, "Q"));
  keys_clear(now);
  // A deliberate, continuous slide to the next key must still work.
  frame(1, 29, 548, 0, 0);
  frame(1, 41, 548, 0, 0);
  frame(1, 56, 548, 0, 0);
  frame(1, 74, 548, 0, 0);
  frame(0, 0, 0, 0, 0);
  assert(!strcmp(state.text, "W"));
  keys_clear(now);
  tap(428, 618);
  tap(428, 618);
  assert(!strcmp(state.text, "Ll"));
  puts("Missing lift, drift, deliberate slide and repeated key passed");
  puts("Rollover, chat, symbols, backspace repeat, cancel and clear passed");
}
