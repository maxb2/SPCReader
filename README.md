# SPCReader

ESP32-S3 firmware that reads measurements from a Mitutoyo SPC (Serial Port Communication) caliper and outputs them over USB serial.

## Hardware

**Target board:** Waveshare ESP32-S3-Zero

The SPC port uses 5V logic; the ESP32-S3 is **not 5V tolerant**. CLK and DATA lines require a resistor voltage divider:

```
SPC line (5V) --[1.8kΩ]--+-- ESP32 GPIO
                           +--[3.6kΩ]-- GND
```

REQ is an output — the 3.3V GPIO drives an NPN transistor base (1kΩ series resistor) to sink the 5V SPC REQ line.

### Wiring

| SPC Pin | ESP32-S3 GPIO | Notes |
|---------|--------------|-------|
| REQ     | 4            | Via NPN transistor |
| CLK     | 5            | Via resistor divider |
| DATA    | 6            | Via resistor divider |

See `DiagramRev2.pdf` for the full schematic.

## Building & Flashing

Requires [PlatformIO](https://platformio.org/).

```bash
pio run                 # Build
pio run -t upload       # Flash to device
pio device monitor      # Open serial monitor (115200 baud)
```

## Output

Two output modes are selectable via `#define` at the top of `src/main.cpp`:

- **`HEX_DATA_OUTPUT`** — raw nybbles as hex (useful for debugging the SPC protocol)
- **`HUMAN_READABLE_OUTPUT`** — decoded measurement with units, printed only when the value changes

Example output with both enabled:
```
fff0f050050f1 5.00 mm
fff0f050051f1 5.10 mm
```

## SPC Protocol

The caliper transmits 13 4-bit nybbles (52 bits) per measurement frame:

| Nybbles | Content |
|---------|---------|
| 0–3     | Preamble (`0xF`) |
| 4       | Sign (`0x0` = +, `0x8` = −) |
| 5–10    | Digits, most significant first |
| 11      | Decimal position |
| 12      | Units (`0` = mm, nonzero = inch) |
