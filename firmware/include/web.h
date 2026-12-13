#pragma once
#include <Arduino.h>

// Web control panel served by the ESP32 itself (plain HTTP, home network only, no password yet).
// Control server on WEB_PORT (REST API + page files from /tars/web/ on the SD card); it can be stopped and started at any time.
namespace Web {
void begin(bool skip);              // from setup(): start unless disabled in config.json or skip (button held at power-on)
void tick();                        // from loop(): performs a requested stop, starts once WiFi is up
void start();                       // request a start (done by tick())
void stop();                        // request a stop (done by tick()); frees the servers' memory
bool running();
String url();                       // "http://<ip>/" ("" when not running)
String statusLine();                // one line for the console and Telegram
void setEnabled(bool on);           // persisted in config.json ("web.enabled"): start at boot or not
bool enabled();
}
