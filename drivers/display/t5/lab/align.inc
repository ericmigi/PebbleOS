// Each group covers a different part of the real keyboard. Alternate hands.
// A highlighted key supplies a known label. Never train from decoder guesses.
static const char zone_keys[4][7] = {"awqsxz", "frdetv", "juyhnb", "likopm"};
enum {
  TARGET_COUNT = 24
};
static struct {
  int8_t dx[TARGET_COUNT], dy[TARGET_COUNT];
  int8_t zone[4], y;
  int n;
  bool active, held, reject, lab_default;
} align;

static char target_letter(int i) {
  static const int order[] = {1, 2, 0, 3};
  return zone_keys[order[i % 4]][i / 4];
}
static int median_delta(const int8_t *v, int count) {
  int sorted[TARGET_COUNT];
  for (int i = 0; i < count; i++) {
    int j = i;
    while (j && v[i] < sorted[j - 1]) {
      sorted[j] = sorted[j - 1];
      --j;
    }
    sorted[j] = v[i];
  }
  return (sorted[count / 2 - 1] + sorted[count / 2]) / 2;
}
static int limit_delta(int value, int bound) {
  return value < -bound ? -bound : value > bound ? bound : value;
}
static void fit_alignment(void) {
  align.lab_default = false;
  for (int z = 0; z < 4; z++) {
    int8_t samples[6];
    int count = 0;
    for (int i = 0; i < TARGET_COUNT; i++)
      if (strchr(zone_keys[z], target_letter(i)))
        samples[count++] = align.dx[i];
    align.zone[z] = limit_delta(median_delta(samples, count), 18);
  }
  align.y = limit_delta(median_delta(align.dy, TARGET_COUNT), 14);
  memset(align.dx, 0, sizeof align.dx);
  memset(align.dy, 0, sizeof align.dy);
}
// Linear interpolation keeps the transformation monotone across seams.
// Heights and widths are expressed in the keyboard's 480 x 400 space.
static int keyboard_dx(int x) {
  static const int trained[] = {80, 180, 300, 395};
  static const int grid[] = {52, 132, 300, 395};
  const int *center = align.lab_default ? grid : trained;
  if (x <= center[0])
    return align.zone[0];
  for (int z = 1; z < 4; z++) {
    if (x <= center[z]) {
      int span = center[z] - center[z - 1];
      return (align.zone[z - 1] * (center[z] - x) + align.zone[z] * (x - center[z - 1])) / span;
    }
  }
  return align.zone[3];
}
static void alignment_input(const gt911_frame_t *frame) {
  if (!frame->count) {
    if (align.held && !align.reject && ++align.n == TARGET_COUNT) {
      fit_alignment();
      align.active = false;
    }
    align.held = align.reject = false;
    return;
  }
  if (frame->count != 1)
    align.reject = true;
  if (align.held || align.reject)
    return;
  kb_key_t keys[36];
  unsigned count = build_page_keys(0, false, keys);
  for (unsigned i = 0; i < count; i++) {
    kb_key_t *k = &keys[i];
    if (k->ch != target_letter(align.n))
      continue;
    int dx = k->x + k->w / 2 - frame->pts[0].x;
    int dy = k->y + k->h / 2 + BOT_Y0 - frame->pts[0].y;
    if (abs(dx) > 40 || abs(dy) > 40) {
      align.reject = true;
      return;
    }
    align.dx[align.n] = dx;
    align.dy[align.n] = dy;
    align.held = true;
    return;
  }
}
static void alignment_page(uint8_t *page) {
  memset(page, 0, 2 * FB_BYTES);
  char count[32];
  snprintf(count, sizeof count, "Keyboard    %d / %d", align.n + 1, TARGET_COUNT);
  draw_centered_label(page, &ios_x4_font_title, count, 240, 138, SHADE_K);
  draw_centered_label(page, &ios_x4_font_text, "Tap the highlighted letter", 240, 193, SHADE_K);
  draw_centered_label(page, &ios_x4_font_mod, "Hold the reader as you normally type", 240, 236,
                      SHADE_K);
  draw_centered_label(page, &ios_x4_font_mod, "Tap Type to cancel", 240, 298, SHADE_K);
  uint8_t *tray = page + FB_BYTES;
  char target = target_letter(align.n);
  char prompt[] = "Tap X";
  prompt[4] = target - 'a' + 'A';
  draw_centered_label(tray, &ios_x4_font_title, prompt, 240, 60, SHADE_K);
  kb_key_t keys[36];
  unsigned n = build_page_keys(0, false, keys);
  for (unsigned i = 0; i < n; i++)
    draw_keycap(tray, &keys[i], keys[i].ch == target, false, false, false);
}
