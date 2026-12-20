// SPDX-License-Identifier: GPL-3.0-or-later
#if defined(HELTEC_LORA_V4_R8) || defined(HELTEC_LORA_V4_ILI9341)

#include "LGFXDisplay.h"
#include <Arduino.h>
#include <esp_heap_caps.h>
#if defined(HELTEC_LORA_V4_ILI9341)
  #include <Preferences.h>
  #include <soc/spi_reg.h>
#endif

#ifndef LGFX_INVERT_COLOR
#if defined(HELTEC_LORA_V4_ILI9341)
  #define LGFX_INVERT_COLOR false // typical ILI9341 panels do not want INVON
#else
  #define LGFX_INVERT_COLOR true  // default: black bg (ST7789 INVON)
#endif
#endif
#ifndef LGFX_RGB_ORDER
  #define LGFX_RGB_ORDER false
#endif
#if defined(HELTEC_LORA_V4_ILI9341)
  #ifndef XPT2046_X_MIN
    #define XPT2046_X_MIN 300
  #endif
  #ifndef XPT2046_X_MAX
    #define XPT2046_X_MAX 3900
  #endif
  #ifndef XPT2046_Y_MIN
    #define XPT2046_Y_MIN 200
  #endif
  #ifndef XPT2046_Y_MAX
    #define XPT2046_Y_MAX 3800
  #endif
  #ifndef XPT2046_OFFSET_ROTATION
    #define XPT2046_OFFSET_ROTATION 0
  #endif
  #ifndef PIN_TOUCH_CS
    #define PIN_TOUCH_CS 44
  #endif
  #ifndef PIN_TOUCH_IRQ
    #define PIN_TOUCH_IRQ -1
  #endif
#endif
// Largest LVGL band this driver ever sees: 240 x LV_DRAW_BUF_LINES (24) px = 5760 px.
#ifndef LGFX_SWAP_BUF_PX
#if defined(HELTEC_LORA_V4_ILI9341)
  #define LGFX_SWAP_BUF_PX 5760
#else
  #define LGFX_SWAP_BUF_PX 6144
#endif
#endif

LGFXDisplay::LGFXDisplay(RefCountedDigitalPin* peripher_power)
  : DisplayDriver(240, 320),
    _periph_power(peripher_power),
    _swap_buf(nullptr),
    _swap_px(0),
    _swap_alloc_failed(false),
    _frame_open(false)
{
  _isOn  = false;
  _color = 0xFFFF;

  // ---- SPI bus config ----
  // SPI2_HOST (FSPI), already begun by SPI.begin() in radio_init(). The micro-SD
  // slot reuses this same bus (bus_shared=true releases it between transactions).
  {
    auto cfg = _bus.config();
    cfg.spi_host    = SPI2_HOST;
    cfg.spi_mode    = 0;
    // 80 MHz (perf pass 2026-08-20) — parity with the plain V4's TFT_eSPI driver on the
    // same ST7789 panel family. History: 20 MHz made a full-screen flush ~61 ms of pure
    // bus time, 40 MHz ~31 ms, 80 MHz ~15 ms. The S3's SPI clock is 80 MHz / n, so the
    // only rungs are 80 / 40 / 26.7 / 20; build with -D LGFX_SPI_WRITE_HZ=40000000 to
    // step back down if a unit shows tearing or garbled bands (the micro-SD shares
    // SCLK/MOSI, so the trace load is higher than the plain V4's).
    cfg.freq_write  = LGFX_SPI_WRITE_HZ;
    cfg.freq_read   = 16000000;
    cfg.spi_3wire   = false;
    cfg.use_lock    = true;
    cfg.dma_channel = SPI_DMA_CH_AUTO;
    cfg.pin_sclk    = PIN_TFT_SCL;   // 16
    cfg.pin_mosi    = PIN_TFT_SDA;   // 15
    // MISO=45 MUST be routed here even though the ST7789 panel is write-only: the
    // shared micro-SD (CS=3) READS its data back over this same pin. LovyanGFX owns
    // SPI2 (it runs first in setup — the display renders fine), so if LGFX leaves
    // MISO unrouted (-1), the later Arduino SPI.begin() can't retrofit it onto the
    // already-initialised bus and every SD read returns nothing. That is exactly the
    // tester signature: a known-good FAT32 card "wants formatting" (FAT can't be read)
    // and f_mkfs hangs (writes go out on MOSI, the read-back verify never lands).
    // readable=false in the panel config still keeps LGFX from ever reading the panel.
    cfg.pin_miso    = PIN_TFT_MISO;  // 45 — needed for shared micro-SD reads
    cfg.pin_dc      = PIN_TFT_DC;    // 48
    _bus.config(cfg);
    _panel.setBus(&_bus);
  }

  // ---- ST7789 panel config ----
  {
    auto cfg = _panel.config();
    cfg.pin_cs          = PIN_TFT_CS;   // 47
    cfg.pin_rst         = PIN_TFT_RST;  // 21
    cfg.pin_busy        = -1;
    cfg.panel_width     = 240;
    cfg.panel_height    = 320;
    cfg.offset_x        = 0;
    cfg.offset_y        = 0;
    cfg.offset_rotation = 0;
    cfg.readable        = false;
    cfg.invert          = LGFX_INVERT_COLOR;  // configurable via -D LGFX_INVERT_COLOR
    cfg.rgb_order       = LGFX_RGB_ORDER;
    cfg.dlen_16bit      = false;
    cfg.bus_shared      = true;
    _panel.config(cfg);
  }

#if defined(HELTEC_LORA_V4_ILI9341)
  // ---- XPT2046 resistive touch config (shared SPI2_HOST / FSPI) ----
  {
    auto cfg = _touch.config();
    cfg.x_min           = XPT2046_X_MIN;
    cfg.x_max           = XPT2046_X_MAX;
    cfg.y_min           = XPT2046_Y_MIN;
    cfg.y_max           = XPT2046_Y_MAX;
    cfg.pin_int         = PIN_TOUCH_IRQ;
    cfg.bus_shared      = true;
    cfg.offset_rotation = XPT2046_OFFSET_ROTATION;
    cfg.spi_host        = SPI2_HOST;
    cfg.freq            = 2500000;
    cfg.pin_sclk        = PIN_TFT_SCL;
    cfg.pin_mosi        = PIN_TFT_SDA;
    cfg.pin_miso        = PIN_TFT_MISO;
    cfg.pin_cs          = PIN_TOUCH_CS;
    _touch.config(cfg);
    _panel.setTouch(&_touch);
  }
#endif

  // ---- Backlight ----
  // Deliberately NOT routed through LGFX's Light_PWM: UITask's applyBrightness()
  // owns GPIO44 on LEDC channel 6 (20 kHz / 8-bit), and a second owner
  // (Light_PWM ch7, 44 kHz / 9-bit, sharing LEDC timer 3) was a latent
  // conflict — any future _lcd.setBrightness() would write 9-bit duty onto a
  // channel that no longer owns the pin. begin()/turnOn()/turnOff() drive the
  // pad directly for the boot-logo window; UITask takes over once the UI is up.

  _lcd.setPanel(&_panel);
}

bool LGFXDisplay::begin() {
  if (_isOn) return true;
  if (_periph_power) _periph_power->claim();

#if defined(HELTEC_LORA_V4_ILI9341)
  pinMode(PIN_TOUCH_CS, OUTPUT);
  digitalWrite(PIN_TOUCH_CS, HIGH);
  #if PIN_TOUCH_IRQ >= 0
    pinMode(PIN_TOUCH_IRQ, INPUT_PULLUP);
  #endif
#endif

  _lcd.init();
#if defined(HELTEC_LORA_V4_ILI9341) && (PIN_TOUCH_IRQ >= 0)
  // LovyanGFX's Touch_XPT2046::init() resets pin_int to floating INPUT; restore pull-up.
  pinMode(PIN_TOUCH_IRQ, INPUT_PULLUP);
#endif
  _lcd.setSwapBytes(true);                         // LVGL pixels are LE; ST7789 needs BE
  // PORTRAIT as-inited (240x320) — the V4-shared UI contract: portrait never calls
  // setDisplayRotation() ("portrait leaves the panel as inited"), landscape calls it with 1/3.
  // The old hardcoded setRotation(1) here put the panel in landscape under portrait frames —
  // the tester's "boot logo in the wrong orientation".
  _lcd.setRotation(0);
#if defined(PIN_TFT_LEDA_CTL) && (PIN_TFT_LEDA_CTL >= 0)
  pinMode(PIN_TFT_LEDA_CTL, OUTPUT);       // boot-logo backlight (UITask's LEDC takes over later)
  digitalWrite(PIN_TFT_LEDA_CTL, HIGH);
#endif
  _lcd.fillScreen(0x0000);

#if defined(HELTEC_LORA_V4_ILI9341)
  // 4-corner XPT2046 calibration persisted in NVS ("xpt_cal").
  // Runs automatically on first boot, when the touchscreen is held down at boot,
  // or when an optional PIN_TOUCH_CAL_BTN (>= 0) is held LOW at boot.
  // (Do NOT use GPIO0/PRG at reset: holding it LOW enters ROM download mode.)
  {
    bool force_cal = false;
  #if defined(PIN_TOUCH_CAL_BTN) && (PIN_TOUCH_CAL_BTN >= 0)
    #if (defined(PIN_BOARD_SDA) && (PIN_TOUCH_CAL_BTN == PIN_BOARD_SDA)) || \
        (defined(PIN_BOARD_SCL) && (PIN_TOUCH_CAL_BTN == PIN_BOARD_SCL))
      #error "PIN_TOUCH_CAL_BTN conflicts with PIN_BOARD_SDA/PIN_BOARD_SCL (board I2C bus)"
    #endif
    pinMode(PIN_TOUCH_CAL_BTN, INPUT_PULLUP);
    force_cal = (digitalRead(PIN_TOUCH_CAL_BTN) == LOW);
  #endif
    if (!force_cal) {
      // Require 3 consecutive touched reads (30 ms apart) to ignore boot noise.
      // Untouched boots return on the first check with zero delay.
      lgfx::touch_point_t tp;
      int hits = 0;
      for (int i = 0; i < 3; ++i) {
        bool down = true;
        #if PIN_TOUCH_IRQ >= 0
          down = (digitalRead(PIN_TOUCH_IRQ) == LOW);
        #endif
        if (down && _lcd.getTouchRaw(&tp, 1) > 0) {
          ++hits;
          if (i < 2) delay(30);
        } else {
          break;
        }
      }
      force_cal = (hits == 3);
    }
    Preferences prefs;
    prefs.begin("xpt_cal", false);
    uint16_t cal[8] = {0};
    if (!force_cal && prefs.getBytesLength("c") == sizeof(cal) &&
        prefs.getBytes("c", cal, sizeof(cal)) == sizeof(cal)) {
      _lcd.setTouchCalibrate(cal);
      Serial.printf("[TOUCH] XPT2046 cal loaded: %u,%u,%u,%u,%u,%u,%u,%u\n",
                    cal[0], cal[1], cal[2], cal[3], cal[4], cal[5], cal[6], cal[7]);
    } else {
      _lcd.fillScreen(0x0000);
      _lcd.setTextColor(0xFFFF, 0x0000);
      _lcd.setTextSize(2);
      _lcd.setCursor(16, 120);
      _lcd.print("Touch Calibration");
      lgfx::touch_point_t tp;
      if (_lcd.getTouchRaw(&tp, 1) > 0) {
        _lcd.setTextSize(1);
        _lcd.setCursor(52, 152);
        _lcd.print("Release screen...");
        uint32_t wait_start = millis();
        while (_lcd.getTouchRaw(&tp, 1) > 0 && (millis() - wait_start) < 5000) delay(20);
        delay(150);
        _lcd.fillRect(0, 148, _lcd.width(), 20, 0x0000);
      }
      _lcd.setTextSize(1);
      _lcd.setCursor(32, 152);
      _lcd.print("Tap the 4 corner targets");
      _lcd.calibrateTouch(cal, TFT_WHITE, TFT_BLACK, 16);
      _lcd.setTouchCalibrate(cal);
      prefs.putBytes("c", cal, sizeof(cal));
      Serial.printf("[TOUCH] XPT2046 cal saved: %u,%u,%u,%u,%u,%u,%u,%u\n",
                    cal[0], cal[1], cal[2], cal[3], cal[4], cal[5], cal[6], cal[7]);
      _lcd.fillScreen(0x0000);
    }
    prefs.end();
  }
#endif

  setLogicalSize(_lcd.width(), _lcd.height());

  _isOn = true;
  Serial.printf("[TFT] LGFXDisplay %dx%d rotation=0 spi=%u Hz\n",
                _lcd.width(), _lcd.height(), (unsigned)LGFX_SPI_WRITE_HZ);
  return true;
}

void LGFXDisplay::turnOn() {
  if (_isOn) return;
  if (_periph_power) _periph_power->claim();
#if defined(PIN_TFT_LEDA_CTL) && (PIN_TFT_LEDA_CTL >= 0)
  pinMode(PIN_TFT_LEDA_CTL, OUTPUT);       // re-route from any LEDC attach back to plain GPIO
  digitalWrite(PIN_TFT_LEDA_CTL, HIGH);
#endif
  _isOn = true;
}
void LGFXDisplay::turnOff() {
  if (!_isOn) return;
  finishFrame();
#if defined(PIN_TFT_LEDA_CTL) && (PIN_TFT_LEDA_CTL >= 0)
  pinMode(PIN_TFT_LEDA_CTL, OUTPUT);
  digitalWrite(PIN_TFT_LEDA_CTL, LOW);
#endif
  _isOn = false;
  if (_periph_power) _periph_power->release();
}
void LGFXDisplay::clear()                     { finishFrame(); _lcd.fillScreen(0x0000); }
void LGFXDisplay::startFrame(ColorVal)        { finishFrame(); _lcd.fillScreen(0x0000); }
void LGFXDisplay::setTextSize(int sz)         { _lcd.setTextSize(sz); }

void LGFXDisplay::setColor(ColorVal c) {
  _color = c;   // ColorVal IS RGB565 (1.17 UIColor)
  _lcd.setTextColor(_color);
}
void LGFXDisplay::setCursor(int x, int y)     { _lcd.setCursor(x, y); }
void LGFXDisplay::print(const char* s)         { _lcd.print(s); }
void LGFXDisplay::fillRect(int x,int y,int w,int h) { _lcd.fillRect(x,y,w,h,_color); }
void LGFXDisplay::drawRect(int x,int y,int w,int h) { _lcd.drawRect(x,y,w,h,_color); }
void LGFXDisplay::drawXbm(int x,int y,const uint8_t* b,int w,int h) { _lcd.drawXBitmap(x,y,b,w,h,_color); }
uint16_t LGFXDisplay::getTextWidth(const char* s) { return _lcd.textWidth(s); }
void LGFXDisplay::endFrame()                  {}

void LGFXDisplay::writePixelsRGB565(int x, int y, int w, int h, const uint16_t* pixels) {
  if (!_isOn || !pixels || w <= 0 || h <= 0) return;
  _lcd.startWrite();
  _lcd.setAddrWindow(x, y, w, h);
  _lcd.writePixels(const_cast<uint16_t*>(pixels), (uint32_t)(w * h));
  _lcd.endWrite();
}

// Async LVGL flush (perf pass 2026-08-20).
//
// LVGL renders little-endian RGB565 into ONE draw buffer; the ST7789 wants big-endian.
// The sync path above hands that buffer to LovyanGFX with setSwapBytes(true), which is
// LGFX's *convert* path: a per-pixel byte swap into 32..256 px chunks, each chunk its own
// DMA kick, and the call only returns once the whole band is on the wire — so LVGL's
// render of band N+1 never overlapped the transfer of band N (13 bands per full frame).
//
// Here the swap is one 16-bit rotate per pixel into our own internal DMA buffer, the band
// goes out as ONE no-convert DMA (swap=false -> src depth == panel depth -> no_convert ->
// Bus_SPI::writeBytes DMA), and we return at once: LVGL renders the next band while the
// SPI drains this one. Ordering is LGFX's: the next writeBytes waits on SPI_USR before it
// starts, and we waitDMA() before overwriting the buffer. One startWrite()/endWrite()
// transaction spans the frame and is closed on the last band, so the micro-SD (bus_shared)
// gets the bus back between frames exactly as before — just with ~13 fewer transaction
// setups per frame. Total bus time is unchanged; what changes is that the CPU is free
// during it.
void LGFXDisplay::flushBandRGB565(int x, int y, int w, int h, const uint16_t* pixels, bool last) {
  if (!_isOn || !pixels || w <= 0 || h <= 0) { if (last) finishFrame(); return; }
  const size_t px = (size_t)w * (size_t)h;
  if (!_swap_buf && !_swap_alloc_failed) {
    _swap_px  = LGFX_SWAP_BUF_PX;
    _swap_buf = (uint16_t*)heap_caps_malloc(_swap_px * sizeof(uint16_t),
                                            MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    if (!_swap_buf) {
      _swap_alloc_failed = true;   // internal DRAM exhausted: stay on the sync path for good
      Serial.println("[TFT] async flush: no internal DMA RAM for the swap buffer; sync flush");
    }
  }
  if (!_swap_buf || px > _swap_px) {          // fallback: synchronous convert path
    writePixelsRGB565(x, y, w, h, pixels);
    if (last) finishFrame();
    return;
  }
  if (!_frame_open) { _lcd.startWrite(); _frame_open = true; }
  _lcd.waitDMA();                             // the previous band may still be reading _swap_buf
  const uint16_t* s = pixels;
  uint16_t*       d = _swap_buf;
  for (size_t i = 0; i < px; ++i) d[i] = __builtin_bswap16(s[i]);
  _lcd.setAddrWindow(x, y, w, h);
  _lcd.writePixelsDMA(_swap_buf, (int32_t)px, /*swap=*/false);   // already panel byte order
  if (last) finishFrame();
}

void LGFXDisplay::finishFrame() {
  if (!_frame_open) return;
  _lcd.waitDMA();
#if defined(HELTEC_LORA_V4_ILI9341)
  // Force LovyanGFX Bus_SPI::writeCommand() to clear _clear_dma_reg and SPI_DMA_CONF_REG(2).
  // Without this, SPI_DMA_TX_ENA stays set after writePixelsDMA(), so XPT2046's CPU-FIFO
  // spi::readBytes() ignores SPI_W0_REG and reads zeros/garbage on ESP32-S3.
  _lcd.writeCommand(0x00);  // ILI9341 NOP
#endif
  _lcd.endWrite();
  _frame_open = false;
}

// UI contract (see UITask applyRotation): called with 1 for ROT_90, 3 for ROT_270; portrait
// stays as-inited (rotation 0). Honor the argument — the old hardcoded 1 ignored it.
void LGFXDisplay::setDisplayRotation(uint8_t r) {
  finishFrame();
  _lcd.setRotation(r & 3);
  setLogicalSize(_lcd.width(), _lcd.height());
}

// Anti-burn-in panel sleep over LGFX's own SPI2 bus (SLPIN stops the oscillator/
// booster/LC drive; panel RAM is retained so wake = SLPOUT and the old frame is
// back with no redraw). Using LGFX's bus — not a second HSPI SPIClass on the same
// pins — is what keeps the shared FSPI display bus intact across a wake.
void LGFXDisplay::panelSleep(bool sleep) {
  // Mirror the hardware-proven V4/T-Deck shim's datasheet timing — LovyanGFX's
  // setSleep writes the bare command with no delay: t_SLPIN wants 5 ms of bus
  // quiet after SLPIN, and >=5 ms must pass after SLPOUT before the next
  // command (the wake path fires backlight + LVGL flushes immediately after).
  finishFrame();
  if (sleep) { _lcd.sleep();  delay(5); }   // SLPIN
  else       { _lcd.wakeup(); delay(6); }   // SLPOUT
}

#if defined(HELTEC_LORA_V4_ILI9341)
bool LGFXDisplay::getTouchPoint(uint16_t& x, uint16_t& y, uint16_t* raw_x, uint16_t* raw_y) {
#if PIN_TOUCH_IRQ >= 0
  if (digitalRead(PIN_TOUCH_IRQ) != LOW) return false;
#endif
  finishFrame();
#if defined(SOC_GDMA_SUPPORTED)
  REG_WRITE(SPI_DMA_CONF_REG(SPI2_HOST + 1), 0);
#endif
  lgfx::touch_point_t tp;
  if (_lcd.getTouchRaw(&tp, 1) == 0) return false;
  if (raw_x) *raw_x = (uint16_t)tp.x;
  if (raw_y) *raw_y = (uint16_t)tp.y;
  _lcd.convertRawXY(&tp, 1);
  x = (tp.x < 0) ? 0 : (uint16_t)tp.x;
  y = (tp.y < 0) ? 0 : (uint16_t)tp.y;
  return true;
}

bool LGFXDisplay::getTouchRaw(uint16_t& rx, uint16_t& ry) {
#if PIN_TOUCH_IRQ >= 0
  if (digitalRead(PIN_TOUCH_IRQ) != LOW) return false;
#endif
  finishFrame();
#if defined(SOC_GDMA_SUPPORTED)
  REG_WRITE(SPI_DMA_CONF_REG(SPI2_HOST + 1), 0);
#endif
  uint16_t tx = 0, ty = 0;
  if (_lcd.getTouchRaw(&tx, &ty) > 0) {
    rx = tx;
    ry = ty;
    return true;
  }
  return false;
}
#endif  // HELTEC_LORA_V4_ILI9341

#endif  // HELTEC_LORA_V4_R8 || HELTEC_LORA_V4_ILI9341
