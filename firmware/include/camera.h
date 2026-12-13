#pragma once
#include <Arduino.h>

// OV2640 on the XIAO ESP32S3 Sense. The sensor is started on first use and powered down after a
// period without captures (it heats up while streaming). Nothing is stored: a frame lives only
// until release().
namespace Camera {
// Grab a fresh JPEG frame. The buffer stays valid (and the camera locked) until release().
bool capture(const uint8_t*& jpg, size_t& len);
// Next frame for live video: same locking rules, but no warm-up frames are thrown away (except after a cold start).
bool grabStream(const uint8_t*& jpg, size_t& len);
void release();
void tick();  // call from loop(): shuts the sensor down when idle

// Runtime settings. A change restarts the sensor, so it applies from the next capture.
bool setResolution(const String& name);  // vga | svga | xga | sxga | uxga (see resolutionNames)
const char* resolution();                // current name
const char* resolutionNames();           // "vga svga xga sxga uxga"
void setOrientation(bool vflip, bool hmirror);
bool vflip();
bool hmirror();
void setQuality(int q);                  // 4..63, lower = better and bigger
int quality();
void printStatus();
}
