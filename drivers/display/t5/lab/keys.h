#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
  uint8_t id;
  uint16_t x, y;
} gt911_point_t;
typedef struct {
  int64_t ts_us;
  uint8_t count;
  bool home_pressed;
  gt911_point_t pts[5];
} gt911_frame_t;
void keys_adjust(int *x, int *y);
void keys_init(uint8_t *cache);
#ifdef T5_KEY_TEST
void keys_test_start(void);
const char *keys_test_text(bool raw);
#endif
bool keys_aligning(void);
void keys_reader_profile(void);
void keys_set_alignment(int x, int y);
void keys_alignment(int *x, int *y);
void keys_get_profile(int8_t data[5]);
bool keys_load_profile(const int8_t data[5]);
void keys_calibrate(void);
void keys_cancel(void);
void keys_input(const gt911_frame_t *frame);
bool keys_tick(int64_t now);
void keys_clear(int64_t now);
bool keys_render(uint8_t *page, int64_t now, bool full);
#ifdef __cplusplus
}
#endif
