#include "env.h"
#include <Wire.h>
#include <Adafruit_BME680.h>
#include "config.h"

namespace {
Adafruit_BME680 bme(&Wire);
bool found = false;
bool haveReading = false;
bool measuring = false;
uint32_t doneAt = 0, lastStart = 0, lastRetry = 0;
Env::Reading last;
portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;

bool startSensor() {
  if (!bme.begin(BME680_ADDR)) return false;
  bme.setTemperatureOversampling(BME680_OS_8X);
  bme.setHumidityOversampling(BME680_OS_2X);
  bme.setPressureOversampling(BME680_OS_4X);
  bme.setIIRFilterSize(BME680_FILTER_SIZE_3);
  bme.setGasHeater(320, 150);  // 320 C for 150 ms
  return true;
}
}  // namespace

namespace Env {
bool begin() {
  if (!BME680_ENABLED) return false;
  found = startSensor();
  if (found) Serial.printf("BME680 ready at 0x%02X\n", BME680_ADDR);
  else Serial.printf("BME680 not found at 0x%02X: check SDA/SCL, 3V3/GND and CS to VCC (SDO low = 0x76, SDO high = 0x77)\n", BME680_ADDR);
  return found;
}

void tick() {
  if (!BME680_ENABLED) return;
  const uint32_t now = millis();
  if (!found) {
    if (now - lastRetry > 30000) {  // hot-plugged or glitched on boot: look again every 30 s
      lastRetry = now;
      found = startSensor();
      if (found) Serial.println("BME680 found");
    }
    return;
  }
  if (!measuring) {
    if (haveReading && now - lastStart < ENV_READ_INTERVAL_MS) return;
    lastStart = now;
    const uint32_t end = bme.beginReading();  // returns when the result will be ready, 0 on a bus error
    if (end == 0) return;
    doneAt = end;
    measuring = true;
    return;
  }
  if ((int32_t)(now - doneAt) < 0) return;  // not ready yet: keep animating the eyes
  measuring = false;
  if (!bme.endReading()) return;
  Reading r;
  r.temperatureC = bme.temperature - ENV_TEMP_OFFSET_C;
  r.humidityPct = bme.humidity;
  r.pressureHpa = bme.pressure / 100.0f;
  r.gasKohm = bme.gas_resistance / 1000.0f;
  r.atMs = now;
  portENTER_CRITICAL(&lock);
  last = r;
  haveReading = true;
  portEXIT_CRITICAL(&lock);
}

bool ready() { return found; }

bool get(Reading& out) {
  portENTER_CRITICAL(&lock);
  const bool ok = haveReading;
  out = last;
  portEXIT_CRITICAL(&lock);
  return ok;
}
}  // namespace Env
