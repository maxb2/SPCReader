#include <Arduino.h>
#include <esp_timer.h>

// When defined, will send SPC data as hexadecimal over serial.
#define HEX_DATA_OUTPUT

// When defined, will convert raw data to human readable string
// and send over serial.
#define HUMAN_READABLE_OUTPUT

// Pin assignments for Waveshare ESP32-S3-Zero
// Avoiding: GPIO0 (BOOT), GPIO19/20 (USB D-/D+), GPIO21 (WS2812), GPIO43/44 (UART0)
//
// IMPORTANT: SPC port uses 5V logic; ESP32-S3 is NOT 5V tolerant.
// CLK and DATA pins require a resistor voltage divider:
//   SPC line (5V) --[1.8kΩ]--+-- ESP32 GPIO
//                             +--[3.6kΩ]-- GND
//   Vout = 5V × 3600/(1800+3600) = 3.33V ✓
//
// REQ is an output driving an NPN transistor base via 1kΩ series resistor.
// 3.3V drive is sufficient to saturate a standard NPN.
static constexpr int PIN_REQ = 4; // OUTPUT → NPN transistor base (1kΩ series)
static constexpr int PIN_CLK = 5; // INPUT_PULLUP, 5V→3.3V via resistor divider
static constexpr int PIN_DAT = 6; // INPUT_PULLUP, 5V→3.3V via resistor divider

static constexpr uint32_t POLL_INTERVAL_MS = 500;
static constexpr uint64_t BIT_TIMEOUT_US   = 500000; // 50ms per bit edge

// Mitutoyo SPC data port transmits 13 4-bit nybbles
// Index  Meaning
//  0-3   Preamble, always 0xF
//  4     Sign: 0x0 = positive, 0x8 = negative
//  5-10  Measurement digits, MSD first
//  11    Decimal position (digits after decimal point)
//  12    Units: 0 = mm, nonzero = inch
byte spcdata[13];

#ifdef HUMAN_READABLE_OUTPUT
float prev_value = -999999.0f;
int   prev_decimal = -1;
byte  prev_units   = 0xFF;
#endif

// Wait for `pin` to reach `level`. Returns false on timeout (50ms).
static bool waitForPin(int pin, int level) {
    uint64_t deadline = esp_timer_get_time() + BIT_TIMEOUT_US;
    while (digitalRead(pin) != level) {
        if (esp_timer_get_time() >= deadline) return false;
    }
    return true;
}

// Read one full 52-bit (13 × 4-bit) SPC frame.
// Returns true on success, false if a timeout occurred mid-frame.
static bool readFrame() {
    digitalWrite(PIN_REQ, LOW); // assert REQ (active low)

    for (int i = 0; i < 13; i++) {
        byte nybble = 0;
        for (int j = 0; j < 4; j++) {
            // Sample DATA at falling CLK edge
            if (!waitForPin(PIN_CLK, HIGH))  { digitalWrite(PIN_REQ, HIGH); return false; }
            if (!waitForPin(PIN_CLK, LOW))   { digitalWrite(PIN_REQ, HIGH); return false; }
            bitWrite(nybble, j, (digitalRead(PIN_DAT) & 0x1));
        }
        // Drop REQ after the first nybble (caliper only needs a brief pulse)
        if (i == 0) {
            digitalWrite(PIN_REQ, HIGH); // de-assert REQ
        }
        spcdata[i] = nybble;
    }
    return true;
}

void setup() {
    Serial.begin(115200);

    pinMode(PIN_REQ, OUTPUT);
    digitalWrite(PIN_REQ, HIGH); // idle high (de-asserted)
    pinMode(PIN_CLK, INPUT_PULLUP);
    pinMode(PIN_DAT, INPUT_PULLUP);

    // Wait up to 3s for USB host to enumerate the CDC port
    uint32_t t0 = millis();
    while (!Serial && (millis() - t0) < 3000) { delay(10); }

    Serial.println("Mitutoyo SPC Reader — ESP32-S3-Zero");
    Serial.println("Pins: REQ=4  CLK=5  DATA=6");

    // Future: WiFi
    // #include <WiFi.h>
    // WiFi.begin(SSID, PASSWORD);
    // ... send measurements via UDP or MQTT

    // Future: BLE
    // #include <BLEDevice.h>
    // BLEDevice::init("SPC Caliper");
    // ... expose measurement as custom GATT characteristic
}

void loop() {
    // Passive listen — no REQ, just wait for the caliper to start clocking
    if (!readFrame()) {
        Serial.println("timeout");
        return;
    }

#ifdef HEX_DATA_OUTPUT
    for (int i = 0; i < 13; i++) {
        Serial.print(spcdata[i], HEX);
    }
#ifdef HUMAN_READABLE_OUTPUT
    Serial.print(" ");
#endif
#endif // HEX_DATA_OUTPUT

#ifdef HUMAN_READABLE_OUTPUT
    // Verify preamble
    if (spcdata[0] != 0xF || spcdata[1] != 0xF ||
        spcdata[2] != 0xF || spcdata[3] != 0xF) {
        Serial.println("bad preamble");
        return;
    }

    // Combine measurement digits into integer, then scale by decimal position.
    // Use integer arithmetic to avoid floating-point rounding in pow().
    long raw = 0;
    for (int i = 5; i <= 10; i++) {
        raw = raw * 10 + spcdata[i];
    }

    int   decimal = spcdata[11];
    float value   = (float)raw;
    long  divisor = 1;
    for (int d = 0; d < decimal; d++) divisor *= 10;
    value /= (float)divisor;

    if (spcdata[4] == 0x8) value *= -1.0f;

    byte units = spcdata[12];

    // Print only when the value or format changes
    if (value != prev_value || decimal != prev_decimal || units != prev_units) {
        prev_value   = value;
        prev_decimal = decimal;
        prev_units   = units;

        Serial.print(value, decimal);
        Serial.println(units == 0 ? " mm" : " in");
    }
#endif // HUMAN_READABLE_OUTPUT

#ifdef HEX_DATA_OUTPUT
    Serial.println();
#endif
}
