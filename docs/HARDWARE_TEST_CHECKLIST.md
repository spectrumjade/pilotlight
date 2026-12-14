# Hardware test checklist

Things that can only be checked on a real board (Seeed XIAO ESP32-S3 unless noted). Everything
else is covered by the firmware build and the host tests in CI. Each phase adds items; tick them
off as they pass on hardware, and note the firmware version you tested.

## Phase 2: skeleton

Flash: `idf.py -p <port> flash monitor` (ESP-IDF v5.5.6).

- [ ] Flashes over the native USB port; the console appears on USB Serial/JTAG.
- [ ] Boot banner shows the version, `Board: Seeed XIAO ESP32-S3`, running slot `ota_0`, and a reset reason.
- [ ] `PSRAM: 8388608 bytes` (octal PSRAM detected at 80 MHz, no PSRAM errors in the boot log).
- [ ] Partition table in the boot log matches `partitions.csv` (nvs 64K, otadata, phy_init, nvs_keys, ota_0/ota_1 3584K, coredump 128K).
- [ ] The user LED (orange, GPIO21) blinks at 1 Hz: confirms the pin and the active-low polarity.
- [ ] Pressing / releasing BOOT logs `BOOT button pressed` / `released`.
- [ ] Holding BOOT while pressing RESET still enters the ROM download mode (strapping unaffected).
- [ ] No brownout or task-watchdog messages during 10 minutes of running.
