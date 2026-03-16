#include <Arduino.h>
#include <esp_timer.h>
#include <WiFi.h>
#include <WebServer.h>

// Define this when using a 3V device (e.g. iGaging) that outputs data
// continuously without a REQ handshake. Removes transistor and voltage
// divider requirements. PIN_REQ is configured as INPUT_PULLDOWN.
// Comment out for 5V Mitutoyo SPC devices (requires NPN transistor and
// resistor dividers on CLK/DAT).
// #define THREE_VOLT_DEVICE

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
// For 3V devices (e.g. iGaging), no voltage dividers or transistor are needed;
// connect CLK and DATA directly. Define THREE_VOLT_DEVICE above.
//
// REQ (5V devices): OUTPUT driving an NPN transistor base via 1kΩ series resistor.
// REQ (3V devices): INPUT_PULLDOWN — internal pulldown holds line low passively.
static constexpr int PIN_REQ = 4; // OUTPUT (5V, NPN transistor) or INPUT_PULLDOWN (3V)
static constexpr int PIN_CLK = 5; // INPUT_PULLUP, 5V→3.3V via resistor divider (or direct for 3V)
static constexpr int PIN_DAT = 6; // INPUT_PULLUP, 5V→3.3V via resistor divider (or direct for 3V)

static constexpr uint32_t POLL_INTERVAL_MS = 500;
static constexpr uint64_t BIT_TIMEOUT_US   = 500000; // 50ms per bit edge

// Mitutoyo SPC data port transmits 13 4-bit nybbles
// Index  Meaning
//  0-3   Preamble, always 0xF
//  4     Sign: 0x0 = positive, 0x8 = negative
//  5-10  Measurement digits, MSD first
//  11    Decimal position (digits after decimal point)
//  12    Units: 0 = mm, nonzero = inch
struct Measurement {
    float value;
    int   decimal; // digits after decimal point
    byte  units;   // 0 = mm, nonzero = inch
    bool  valid;   // false until first successful frame
};
static Measurement       g_measurement = { 0.0f, 0, 0, false };
static SemaphoreHandle_t g_mutex       = nullptr;
static WebServer         server(80);

static const char INDEX_HTML[] = R"html(<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Caliper</title>
<style>
  body {
    margin: 0;
    display: flex;
    flex-direction: column;
    align-items: center;
    justify-content: center;
    min-height: 100vh;
    background: #1a1a1a;
    color: #e0e0e0;
    font-family: monospace;
  }
  #value {
    font-size: 5rem;
    font-weight: bold;
    letter-spacing: 0.05em;
    color: #4fc3f7;
  }
  #units {
    font-size: 2rem;
    margin-top: 0.5rem;
    color: #90a4ae;
  }
  #status {
    margin-top: 2rem;
    font-size: 0.9rem;
    color: #546e7a;
  }
</style>
</head>
<body>
<div id="value">--</div>
<div id="units">--</div>
<div id="status">connecting...</div>
<script>
async function poll() {
  try {
    const r = await fetch('/value');
    const d = await r.json();
    if (d.valid) {
      document.getElementById('value').textContent = d.value.toFixed(d.decimal);
      document.getElementById('units').textContent = d.units;
      document.getElementById('status').textContent = 'live';
    } else {
      document.getElementById('status').textContent = 'waiting for reading...';
    }
  } catch(e) {
    document.getElementById('status').textContent = 'error: ' + e.message;
  }
}
poll();
setInterval(poll, 500);
</script>
</body>
</html>
)html";

// Wait for `pin` to reach `level`. Returns false on timeout (50ms).
static bool waitForPin(int pin, int level) {
    uint64_t deadline = esp_timer_get_time() + BIT_TIMEOUT_US;
    while (digitalRead(pin) != level) {
        if (esp_timer_get_time() >= deadline) return false;
    }
    return true;
}

// Read one full 52-bit (13 × 4-bit) SPC frame into caller-supplied buffer.
// Returns true on success, false if a timeout occurred mid-frame.
static bool readFrame(byte* spcdata) {
#ifndef THREE_VOLT_DEVICE
    digitalWrite(PIN_REQ, HIGH); // transistor ON → SPC REQ pulled to GND (asserted)
#endif

    for (int i = 0; i < 13; i++) {
        byte nybble = 0;
        for (int j = 0; j < 4; j++) {
            // Sample DATA at falling CLK edge
            if (!waitForPin(PIN_CLK, HIGH))  {
#ifndef THREE_VOLT_DEVICE
                digitalWrite(PIN_REQ, LOW); // transistor OFF → de-assert on timeout
#endif
                return false;
            }
            if (!waitForPin(PIN_CLK, LOW))   {
#ifndef THREE_VOLT_DEVICE
                digitalWrite(PIN_REQ, LOW); // transistor OFF → de-assert on timeout
#endif
                return false;
            }
            bitWrite(nybble, j, (digitalRead(PIN_DAT) & 0x1));
        }
        // Drop REQ after the first nybble (caliper only needs a brief pulse)
        if (i == 0) {
#ifndef THREE_VOLT_DEVICE
            digitalWrite(PIN_REQ, LOW); // transistor OFF → SPC REQ de-asserted
#endif
        }
        spcdata[i] = nybble;
    }
    return true;
}

static void handleRoot() {
    server.send(200, "text/html", INDEX_HTML);
}

static void handleValue() {
    Measurement m;
    xSemaphoreTake(g_mutex, portMAX_DELAY);
    m = g_measurement;
    xSemaphoreGive(g_mutex);

    char buf[128];
    if (m.valid) {
        snprintf(buf, sizeof(buf),
            "{\"valid\":true,\"value\":%.6f,\"decimal\":%d,\"units\":\"%s\"}",
            m.value, m.decimal, m.units == 0 ? "mm" : "in");
    } else {
        snprintf(buf, sizeof(buf), "{\"valid\":false}");
    }
    server.send(200, "application/json", buf);
}

static void spcTask(void*) {
    byte  spcdata[13];
    float prev_value   = -999999.0f;
    int   prev_decimal = -1;
    byte  prev_units   = 0xFF;

    for (;;) {
        if (!readFrame(spcdata)) {
            Serial.println("timeout");
            continue;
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
            continue;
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

        // Update shared measurement under mutex
        xSemaphoreTake(g_mutex, portMAX_DELAY);
        g_measurement = { value, decimal, units, true };
        xSemaphoreGive(g_mutex);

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
}

void setup() {
    Serial.begin(115200);

#ifdef THREE_VOLT_DEVICE
    pinMode(PIN_REQ, INPUT_PULLDOWN); // 3V device: hold REQ low via pulldown
#else
    pinMode(PIN_REQ, OUTPUT);
    digitalWrite(PIN_REQ, LOW); // idle low (transistor off = SPC REQ de-asserted)
#endif
    pinMode(PIN_CLK, INPUT_PULLUP);
    pinMode(PIN_DAT, INPUT_PULLUP);

    // Wait up to 3s for USB host to enumerate the CDC port
    uint32_t t0 = millis();
    while (!Serial && (millis() - t0) < 3000) { delay(10); }

    Serial.println("Mitutoyo SPC Reader — ESP32-S3-Zero");
    Serial.println("Pins: REQ=4  CLK=5  DATA=6");

    g_mutex = xSemaphoreCreateMutex();

    // Connect to WiFi
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    Serial.print("Connecting to WiFi");
    uint32_t wt0 = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - wt0) < 10000) {
        delay(250);
        Serial.print(".");
    }
    if (WiFi.status() == WL_CONNECTED) {
        Serial.print("\nIP: ");
        Serial.println(WiFi.localIP());
    } else {
        Serial.println("\nWiFi connect failed — web server disabled");
    }

    server.on("/",      handleRoot);
    server.on("/value", handleValue);
    server.begin();

    xTaskCreatePinnedToCore(spcTask, "spcTask", 4096, nullptr, 2, nullptr, 0);
}

void loop() {
    server.handleClient();
    delay(1);
}
