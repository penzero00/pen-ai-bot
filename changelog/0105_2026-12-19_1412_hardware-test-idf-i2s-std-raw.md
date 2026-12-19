# 0105 — Raw ESP-IDF `driver/i2s_std.h` loopback test proves `GPIO 6 (SD)` is floating

- **Date/Time:** 2026-12-19 14:12 +08:00
- **AI model:** Gemini 4 Neon (High)
- **Env:** `hardware-test` (`firmware/src/diag_main.cpp`)

## Changes

- `firmware/src/diag_main.cpp`:
  - Replaced Arduino `ESP_I2S` (`micI2s`) with native ESP-IDF `driver/i2s_std.h` on `I2S_NUM_0` RX (`SD=6`, `WS=4`, `SCK=5`, 16 kHz, 32-bit stereo, Philips standard, internal pull-down enabled on `PIN_MIC_SD`).
  - Bypassed all filters, noise suppression, and VAD (raw left slot with simple DC blocker + 4× gain).
  - Updated `[RecordVU]` to report peak `winRawPeak`, `winLpp`, and `winRpp` across the full 250 ms print window.

## Live Verification (`COM7`, 115200 baud)

- `python -m platformio run -e hardware-test --target upload --upload-port COM7` — **SUCCESS** (`RAM: 7.0%`, `Flash: 9.4%`).
- Serial output:
  - `[Mic] IDF i2s_std I2S0 new=0 init=0 en=0 SD=6 WS=4 SCK=5 (pulldown ON)`
  - `[RecordVU] RawPeak:   0 | Lpp:    0 Rpp:    0 wL:00000000 wR:00000000` (continuously on both recording cycles; first frame showed startup transient `wL:AAAAAAAB wR:FFFFFFFE`).

## Proof / Verdict

- Without pull-down (prior `hardware-test`): `wL:FFFFFFFF wR:FFFFFFFF` (`Lpp:0 Rpp:0`).
- With weak internal pull-down (~45 kΩ) enabled (native ESP-IDF `driver/i2s_std.h`, `new=0 init=0 en=0`): `wL:00000000 wR:00000000` (`Lpp:0 Rpp:0`).
- **A ~45 kΩ internal pull-down completely flipped `GPIO 6` from all-1s (`FFFFFFFF`) to all-0s (`00000000`), proving `GPIO 6` is electrically floating (high-Z) and not being driven by the INMP441.** Neither `ESP_I2S` nor noise suppression/VAD caused this.
