# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

ESP32-S3 firmware that reads Mitutoyo SPC (Serial Port Communication) data from precision measurement instruments (calipers) and outputs readings over USB serial. Written in C++ with the Arduino framework, built via PlatformIO.

Target hardware: **Waveshare ESP32-S3-Zero**

## Build & Flash Commands

```bash
pio run                    # Build
pio run -t upload          # Build and flash to device
pio device monitor         # Open serial monitor (115200 baud)
pio run -t upload && pio device monitor  # Flash and immediately monitor
pio run -t clean           # Clean build artifacts
```

## Architecture

All firmware lives in `src/main.cpp` — this is the entire application.

### SPC Protocol

The Mitutoyo SPC port transmits 13 4-bit nybbles (52 bits) per frame:

| Index | Meaning |
|-------|---------|
| 0–3   | Preamble, always `0xF` |
| 4     | Sign: `0x0` = positive, `0x8` = negative |
| 5–10  | Measurement digits, MSD first |
| 11    | Decimal position (digits after decimal point) |
| 12    | Units: `0` = mm, nonzero = inch |

### Pin Assignments (GPIO)

| Pin | Direction | Purpose |
|-----|-----------|---------|
| 4 (REQ) | OUTPUT (5V) or INPUT_PULLDOWN (3V) | 5V: assert low via NPN transistor to request a reading. 3V (`THREE_VOLT_DEVICE`): internal pulldown holds line low passively — no transistor needed. |
| 5 (CLK) | INPUT_PULLUP | Clock from caliper; 5V→3.3V via resistor divider (1.8kΩ + 3.6kΩ); connect directly for 3V devices |
| 6 (DAT) | INPUT_PULLUP | Data from caliper; same voltage divider; connect directly for 3V devices |

**Avoid:** GPIO0 (BOOT), GPIO19/20 (USB D±), GPIO21 (WS2812), GPIO43/44 (UART0)

### Output Modes

Controlled by preprocessor defines at the top of `main.cpp`:

- `HEX_DATA_OUTPUT` — print raw nybbles as hex
- `HUMAN_READABLE_OUTPUT` — decode to float with units; suppresses duplicate readings

Both can be active simultaneously (hex output gets a space separator before the human-readable value).

### Key Functions

- `waitForPin(pin, level)` — polls a pin with a 50ms timeout using `esp_timer_get_time()`
- `readFrame()` — asserts REQ, reads 52 bits by sampling DATA at each falling CLK edge, de-asserts REQ after the first nybble
- `loop()` — calls `readFrame()` continuously; on timeout prints `"timeout"` and retries

### Planned Extensions (noted in code)

WiFi (UDP/MQTT) and BLE (custom GATT characteristic) stubs are commented out in `setup()`.

## Hardware Notes

- The ESP32-S3 is **not 5V tolerant** — CLK and DATA lines require the resistor voltage divider for 5V Mitutoyo devices.
- REQ is driven through an NPN transistor so the 3.3V ESP32 output can sink the 5V SPC REQ line (5V devices only).
- **3V devices (e.g. iGaging):** No voltage dividers or transistor required. Connect CLK and DATA directly. Define `THREE_VOLT_DEVICE` in `main.cpp`; REQ is configured as `INPUT_PULLDOWN` to hold the line low passively, and all REQ `digitalWrite` calls are compiled out.
- USB CDC mode is mandatory (`-DARDUINO_USB_MODE=1 -DARDUINO_USB_CDC_ON_BOOT=1`); `Serial` won't work without these build flags.
- `setup()` waits up to 3 seconds for USB host enumeration before proceeding.
