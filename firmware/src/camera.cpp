#include "camera.h"
#include <esp_camera.h>
#include "config.h"

namespace {
struct Res { const char* name; framesize_t size; uint16_t w, h; };
constexpr Res RES[] = {
  {"vga", FRAMESIZE_VGA, 640, 480},   {"svga", FRAMESIZE_SVGA, 800, 600},   {"xga", FRAMESIZE_XGA, 1024, 768},
  {"sxga", FRAMESIZE_SXGA, 1280, 1024}, {"uxga", FRAMESIZE_UXGA, 1600, 1200},
};
int resIdx = 0;  // vga
bool optVflip = CAMERA_VFLIP, optHmirror = CAMERA_HMIRROR;
int optQuality = CAMERA_JPEG_QUALITY;

// Seeed XIAO ESP32S3 Sense camera connector (internal to the expansion board).
camera_config_t makeConfig() {
  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_0;
  c.ledc_timer = LEDC_TIMER_0;
  c.pin_d0 = 15; c.pin_d1 = 17; c.pin_d2 = 18; c.pin_d3 = 16;
  c.pin_d4 = 14; c.pin_d5 = 12; c.pin_d6 = 11; c.pin_d7 = 48;
  c.pin_xclk = 10; c.pin_pclk = 13; c.pin_vsync = 38; c.pin_href = 47;
  c.pin_sccb_sda = 40; c.pin_sccb_scl = 39;
  c.pin_pwdn = -1; c.pin_reset = -1;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_JPEG;
  c.frame_size = RES[resIdx].size;
  c.jpeg_quality = optQuality;
  c.fb_count = 2;  // PSRAM; the second buffer keeps live video smooth
  c.fb_location = CAMERA_FB_IN_PSRAM;
  c.grab_mode = CAMERA_GRAB_LATEST;
  return c;
}

SemaphoreHandle_t lock = nullptr;  // held from capture() to release()
bool started = false;
camera_fb_t* fb = nullptr;
uint32_t lastUse = 0;

bool start() {
  camera_config_t cfg = makeConfig();
  const uint32_t t = millis();
  esp_err_t err = esp_camera_init(&cfg);
  if (err != ESP_OK) {
    Serial.printf("camera: init failed (0x%x): is the camera ribbon seated on the Sense board?\n", err);
    return false;
  }
  sensor_t* s = esp_camera_sensor_get();
  if (s) {
    s->set_vflip(s, optVflip);
    s->set_hmirror(s, optHmirror);
  }
  Serial.printf("camera: started in %lu ms (sensor PID 0x%02x)\n", (unsigned long)(millis() - t), s ? s->id.PID : 0);
  return true;
}
}  // namespace

namespace {
bool grab(const uint8_t*& jpg, size_t& len, bool warm) {
  if (!lock) lock = xSemaphoreCreateMutex();
  xSemaphoreTake(lock, portMAX_DELAY);
  const uint32_t t0 = millis();
  bool fresh = false;
  if (!started) {
    if (!start()) { xSemaphoreGive(lock); return false; }
    started = true;
    fresh = true;
  }
  // After a cold start the first frames are dark (auto exposure still settling); otherwise one old
  // frame may be sitting in the driver. Throw those away and keep the next one. Live video skips the
  // second case: it asks for frames back to back.
  for (int i = fresh ? 6 : (warm ? 2 : 0); i > 0; i--) {
    camera_fb_t* old = esp_camera_fb_get();
    if (old) esp_camera_fb_return(old);
  }
  fb = esp_camera_fb_get();
  if (!fb) {
    Serial.println("camera: no frame (timeout)");
    esp_camera_deinit();
    started = false;
    xSemaphoreGive(lock);
    return false;
  }
  jpg = fb->buf;
  len = fb->len;
  if (warm) Serial.printf("camera: %ux%u JPEG %u KB in %lu ms\n", fb->width, fb->height, (unsigned)(len / 1024),
                          (unsigned long)(millis() - t0));
  return true;  // lock stays held until release()
}

// Stop the sensor so the next capture starts it with the new settings.
void restart() {
  if (!lock) lock = xSemaphoreCreateMutex();
  xSemaphoreTake(lock, portMAX_DELAY);
  if (started) { esp_camera_deinit(); started = false; }
  xSemaphoreGive(lock);
}
}  // namespace

namespace Camera {
bool capture(const uint8_t*& jpg, size_t& len) { return grab(jpg, len, true); }
bool grabStream(const uint8_t*& jpg, size_t& len) { return grab(jpg, len, false); }

bool setResolution(const String& name) {
  String n = name;
  n.trim();
  n.toLowerCase();
  for (size_t i = 0; i < sizeof(RES) / sizeof(RES[0]); i++) {
    if (n != RES[i].name) continue;
    if ((int)i != resIdx) { resIdx = i; restart(); }
    return true;
  }
  return false;
}
const char* resolution() { return RES[resIdx].name; }
const char* resolutionNames() { return "vga svga xga sxga uxga"; }
void setOrientation(bool v, bool h) {
  if (v == optVflip && h == optHmirror) return;
  optVflip = v;
  optHmirror = h;
  restart();
}
bool vflip() { return optVflip; }
bool hmirror() { return optHmirror; }
void setQuality(int q) {
  q = constrain(q, 4, 63);
  if (q == optQuality) return;
  optQuality = q;
  restart();
}
int quality() { return optQuality; }
void printStatus() {
  Serial.printf("camera: %s (%ux%u), quality %d, vflip %s, hmirror %s, sensor %s\n", RES[resIdx].name, RES[resIdx].w,
                RES[resIdx].h, optQuality, optVflip ? "on" : "off", optHmirror ? "on" : "off", started ? "running" : "off");
}

void release() {
  if (fb) { esp_camera_fb_return(fb); fb = nullptr; }
  lastUse = millis();
  if (lock) xSemaphoreGive(lock);
}

void tick() {
  if (!started || !lock || millis() - lastUse < CAMERA_IDLE_OFF_MS) return;
  if (xSemaphoreTake(lock, 0) != pdTRUE) return;  // a capture is in progress
  esp_camera_deinit();
  started = false;
  Serial.println("camera: powered down (idle)");
  xSemaphoreGive(lock);
}
}  // namespace Camera
