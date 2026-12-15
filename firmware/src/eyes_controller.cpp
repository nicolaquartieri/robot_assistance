#include "eyes_controller.h"
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SH110X.h>
#include "eyes_render.h"
#include "env.h"
#include "config.h"

namespace {
Adafruit_SH1106G display(OLED_WIDTH, OLED_HEIGHT, &Wire, -1);
eyes::Renderer<Adafruit_SH1106G> face(display);

volatile Emotion pending = Emotion::Neutral;
volatile bool changed = true;

// A glitch (e.g. amp noise) can leave the bus stuck; the ESP32 I2C driver then rejects every
// write with ESP_ERR_INVALID_STATE. Free a slave holding SDA low, then restart the bus and display.
void recoverBus() {
  Serial.println("I2C bus stuck: recovering");
  Wire.end();
  pinMode(PIN_I2C_SDA, INPUT_PULLUP);
  pinMode(PIN_I2C_SCL, OUTPUT);
  for (int i = 0; i < 9; i++) {
    digitalWrite(PIN_I2C_SCL, LOW);
    delayMicroseconds(5);
    digitalWrite(PIN_I2C_SCL, HIGH);
    delayMicroseconds(5);
  }
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.setClock(I2C_CLOCK_HZ);
  display.begin(OLED_ADDR, true);
  Env::begin();
}

bool oledResponds() {
  Wire.beginTransmission(OLED_ADDR);
  return Wire.endTransmission() == 0;
}

void renderTask(void*) {
  uint32_t lastCheck = 0, lastFrame = 0;
  for (;;) {
    if (millis() - lastCheck > 1000) {
      lastCheck = millis();
      if (!oledResponds()) recoverBus();
    }
    Env::tick();
    if (changed) {
      changed = false;
      face.set(pending);
    }
    if (millis() - lastFrame >= 1000 / EYES_FPS) {
      lastFrame = millis();
      face.frame(lastFrame);
      display.display();
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}
}  // namespace

namespace Eyes {
void begin() {
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.setClock(I2C_CLOCK_HZ);
  if (!display.begin(OLED_ADDR, true)) {
    Serial.printf("OLED init failed at 0x%02X: check SDA/SCL and 3V3/GND\n", OLED_ADDR);
    return;
  }
  Serial.println("OLED ready");
  Env::begin();
  display.clearDisplay();
  display.display();
  face.begin(OLED_WIDTH, OLED_HEIGHT);
  xTaskCreatePinnedToCore(renderTask, "eyes", 6144, nullptr, 1, nullptr, 1);
}

void set(Emotion e) {
  pending = e;
  changed = true;
}

bool parse(const String& n, Emotion& out) {
  for (uint8_t i = 0; i < static_cast<uint8_t>(Emotion::Count); i++) {
    if (n.equalsIgnoreCase(emotionName(static_cast<Emotion>(i)))) {
      out = static_cast<Emotion>(i);
      return true;
    }
  }
  return false;
}

const char* name(Emotion e) { return emotionName(e); }
}  // namespace Eyes
