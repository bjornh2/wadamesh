// SPDX-License-Identifier: GPL-3.0-or-later
// Heltec WiFi LoRa 32 V4 / V4.3 (S3R2) + external ILI9341 + XPT2046 touch driver.
// Implements the shared HeltecV4CapTouch.h API on top of LovyanGFX's XPT2046
// driver, sharing SPI2_HOST (FSPI) with the ILI9341 display. Polled inline on
// Core 1 (never async on Core 0) so touch transactions never race display flushes.

#if defined(HAS_HELTEC_V4_XPT2046) && defined(ESP32)

#include "HeltecV4CapTouch.h"
#include <Arduino.h>
#include <helpers/ui/MomentaryButton.h>
#include <LGFXDisplay.h>

extern LGFXDisplay display;

#ifndef HELTEC_V4_TOUCH_LONG_MS
  #define HELTEC_V4_TOUCH_LONG_MS 1000
#endif
#ifndef HELTEC_V4_TOUCH_LONG_MOVE_MAX
  #define HELTEC_V4_TOUCH_LONG_MOVE_MAX 18
#endif
#ifndef HELTEC_V4_TOUCH_SWIPE_MIN
  #define HELTEC_V4_TOUCH_SWIPE_MIN 36
#endif
#ifndef HELTEC_V4_TOUCH_SWIPE_INVERT
  #define HELTEC_V4_TOUCH_SWIPE_INVERT 0
#endif

namespace {
bool s_ready = false;
bool s_down = false;
bool s_long_dispatched = false;
bool s_live = false;
bool s_live_delivered = false;
bool s_swiping_now = false;
bool s_tap_pending = false;
bool s_swipe_pending = false;

unsigned long s_down_at = 0;
unsigned long s_last_seen_ms = 0;
uint8_t s_release_misses = 0;
constexpr uint8_t RELEASE_DEBOUNCE = 1;

uint16_t s_start_x = 0, s_start_y = 0;
uint16_t s_last_x = 0, s_last_y = 0;
uint16_t s_live_x = 0, s_live_y = 0;
uint16_t s_tap_x = 0, s_tap_y = 0;
uint16_t s_raw_x = 0, s_raw_y = 0;
int8_t s_swipe_x = 0, s_swipe_y = 0;

uint8_t s_ui_rotation = 0;
uint8_t s_point_rotation = 0;

void clampToDisplay(uint16_t* x, uint16_t* y) {
  const int w = display.width();
  const int h = display.height();
  if (w > 0 && *x >= (uint16_t)w) *x = (uint16_t)(w - 1);
  if (h > 0 && *y >= (uint16_t)h) *y = (uint16_t)(h - 1);
}

void rotateSwipeDelta(int rdx, int rdy, int* odx, int* ody) {
  // When the panel is hardware-rotated, LovyanGFX already reports coordinates
  // in the rotated logical frame. Only rotate deltas when the UI is turned in
  // software (transient landscape keyboard while panel stays portrait).
  if (s_point_rotation != 0 || s_ui_rotation == 0) {
    *odx = rdx;
    *ody = rdy;
    return;
  }
  switch (s_ui_rotation) {
    case 1:  *odx =  rdy; *ody = -rdx; break;
    case 2:  *odx = -rdx; *ody = -rdy; break;
    case 3:  *odx = -rdy; *ody =  rdx; break;
    default: *odx =  rdx; *ody =  rdy; break;
  }
}
}  // namespace

bool heltecV4CapTouchBegin() {
  s_ready = true;
  return true;
}

int heltecV4CapTouchCheck() {
  if (!s_ready) {
    s_live = false;
    return BUTTON_EVENT_NONE;
  }

  uint16_t x = 0, y = 0, rx = 0, ry = 0;
  bool now = display.getTouchPoint(x, y, &rx, &ry);
  if (now) {
    clampToDisplay(&x, &y);
    s_raw_x = rx;
    s_raw_y = ry;
    s_last_seen_ms = millis();
    s_release_misses = 0;
  } else if (s_down && s_release_misses < RELEASE_DEBOUNCE &&
             (unsigned long)(millis() - s_last_seen_ms) < 25) {
    ++s_release_misses;
    return BUTTON_EVENT_NONE;
  }

  if (now && !s_down) {
    s_down = true;
    s_down_at = millis();
    s_long_dispatched = false;
    s_live_delivered = false;
    s_start_x = s_last_x = x;
    s_start_y = s_last_y = y;
    s_live_x = x;
    s_live_y = y;
    s_swiping_now = false;
    s_live = true;
    Serial.printf("[TOUCH] down (%u,%u) raw=(%u,%u)\n",
                  (unsigned)x, (unsigned)y, (unsigned)rx, (unsigned)ry);
  } else if (now && s_down) {
    s_last_x = x;
    s_last_y = y;
    s_live_x = x;
    s_live_y = y;
    s_live = true;

    int rdx = (int)s_last_x - (int)s_start_x;
    int rdy = (int)s_last_y - (int)s_start_y;
    int dx = 0, dy = 0;
    rotateSwipeDelta(rdx, rdy, &dx, &dy);
    int adx = dx < 0 ? -dx : dx;
    int ady = dy < 0 ? -dy : dy;

    if (!s_swiping_now && adx >= HELTEC_V4_TOUCH_SWIPE_MIN && adx > ady) {
      s_swiping_now = true;
    }
    if (!s_long_dispatched && s_down_at > 0 &&
        (unsigned long)(millis() - s_down_at) >= (unsigned long)HELTEC_V4_TOUCH_LONG_MS &&
        adx <= HELTEC_V4_TOUCH_LONG_MOVE_MAX && ady <= HELTEC_V4_TOUCH_LONG_MOVE_MAX) {
      s_long_dispatched = true;
      return BUTTON_EVENT_LONG_PRESS;
    }
  } else if (!now && s_down) {
    s_live = false;
    s_down = false;
    s_swiping_now = false;
    unsigned long dur = (s_down_at > 0) ? (unsigned long)(millis() - s_down_at) : 0;
    s_down_at = 0;
    Serial.printf("[TOUCH] up (%u,%u) dur=%lums\n", (unsigned)s_last_x, (unsigned)s_last_y, dur);

    int rdx = (int)s_last_x - (int)s_start_x;
    int rdy = (int)s_last_y - (int)s_start_y;
    int dx = 0, dy = 0;
    rotateSwipeDelta(rdx, rdy, &dx, &dy);
    int adx = dx < 0 ? -dx : dx;
    int ady = dy < 0 ? -dy : dy;

    if (!s_long_dispatched && adx >= HELTEC_V4_TOUCH_SWIPE_MIN && adx > (ady + 8)) {
      bool swipe_left = dx < 0;
#if HELTEC_V4_TOUCH_SWIPE_INVERT
      swipe_left = !swipe_left;
#endif
      s_swipe_x = swipe_left ? -1 : 1;
      s_swipe_y = 0;
      s_swipe_pending = true;
      s_long_dispatched = false;
      return swipe_left ? BUTTON_EVENT_DOUBLE_CLICK : BUTTON_EVENT_TRIPLE_CLICK;
    }
    if (!s_long_dispatched && ady >= HELTEC_V4_TOUCH_SWIPE_MIN && ady > (adx + 8)) {
      s_swipe_x = 0;
      s_swipe_y = (dy < 0) ? -1 : 1;
      s_swipe_pending = true;
      s_long_dispatched = false;
      return BUTTON_EVENT_NONE;
    }
    if (!s_long_dispatched && dur >= 12 && dur < (unsigned long)HELTEC_V4_TOUCH_LONG_MS) {
      s_tap_x = s_last_x;
      s_tap_y = s_last_y;
      if (!s_live_delivered) s_tap_pending = true;
      s_long_dispatched = false;
      return BUTTON_EVENT_CLICK;
    }
    s_long_dispatched = false;
  }

  return BUTTON_EVENT_NONE;
}

bool heltecV4CapTouchPopTap(uint16_t* x, uint16_t* y) {
  if (!s_tap_pending) return false;
  s_tap_pending = false;
  if (x) *x = s_tap_x;
  if (y) *y = s_tap_y;
  return true;
}

bool heltecV4CapTouchGetLive(uint16_t* x, uint16_t* y) {
  if (!s_live) return false;
  s_live_delivered = true;
  if (x) *x = s_live_x;
  if (y) *y = s_live_y;
  return true;
}

bool heltecV4CapTouchPopSwipe(int8_t* x_dir, int8_t* y_dir) {
  if (!s_swipe_pending) return false;
  s_swipe_pending = false;
  if (x_dir) *x_dir = s_swipe_x;
  if (y_dir) *y_dir = s_swipe_y;
  s_swipe_x = 0;
  s_swipe_y = 0;
  return true;
}

bool heltecV4CapTouchStartBackgroundPoll(uint32_t) { return false; }
bool heltecV4CapTouchIsAsyncPolling() { return false; }
bool heltecV4CapTouchIsSwiping() { return s_swiping_now; }
void heltecV4CapTouchSetRotation(uint8_t lvgl_rot) { s_ui_rotation = lvgl_rot & 3; }
void heltecV4CapTouchSetSlowPoll(bool) {}
void heltecV4CapTouchSetPointRotation(uint8_t lvgl_rot) { s_point_rotation = lvgl_rot & 3; }
const char* heltecV4CapTouchDebug() { return "Heltec V4 ILI9341 XPT2046"; }

void heltecV4CapTouchGetRaw(uint16_t* rx, uint16_t* ry) {
  if (rx) *rx = s_raw_x;
  if (ry) *ry = s_raw_y;
}

#endif  // HAS_HELTEC_V4_XPT2046 && ESP32

