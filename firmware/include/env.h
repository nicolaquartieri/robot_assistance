#pragma once
#include <Arduino.h>

// BME680 on the shared I2C bus. It is polled from the eyes task (the only owner of the bus) so the
// display and the sensor never interleave a transaction; everyone else just reads the last values.
namespace Env {
struct Reading {
  float temperatureC = 0;
  float humidityPct = 0;
  float pressureHpa = 0;
  float gasKohm = 0;  // raw gas resistance: only meaningful relative to its own history (no IAQ without Bosch BSEC)
  uint32_t atMs = 0;  // millis() of the measurement
};

bool begin();                // call after Wire.begin, from the task that will call tick()
void tick();                 // non-blocking, call often
bool ready();                // sensor found at BME680_ADDR
bool get(Reading& out);      // thread-safe copy of the last measurement; false until the first one
}
