# TODO for Heltec LoRa v4.3 (not V8)

- after boot, sometimes the scree are blank, is it short of memory to start LVGL?
- reduce to only support ble connection
- disable GPS (until I have one)
- disable BME280 (until I want one)
- disable MQTT if it's implemented

## Boot logging 2026-12-20

```
---- Reopened serial port COM18 ----
[TOUCH] XPT2046 cal loaded: 3904,334,3870,3799,298,331,282,3758
[TFT] LGFXDisplay 240x320 rotation=0 spi=40000000 Hz
[BOOT] radio ok
[BOOT] touch_boot_n=17 reason=1 nvs_free_entries=518
[BOOT] storage: SPIFFS
[PREFS] backend = FILE /prefs
[BOOT] mesh ok
[BOOT] wifiConfig ok
[BOOT] serial_interface ok
[boot] BLE co-init OK (wifi=0 free=127252 maxblk=114676)
[HIST] loaded 4 records from 1 segments (cap 48), ring 4/500
[MEM] boot int: total=266056 free=67192 largest=59380 minfree=67180 | psram free=1535523
[BOOT] ui ready
[STALL] ui:ctdirty 558ms
[BOOT] splash done: 2817 ms of animation in 4119 ms
[PREFS] slow FATFS mkdir /prefs/touch.alt slot b: 205ms
[PREFS] slow FATFS open /prefs/touch.alt slot b: 216ms
[PREFS] slow snapshot /prefs/touch.kv slot b: 433ms
[STALL] ui:other 203ms
[STALL] ui:lvgl 219ms
```