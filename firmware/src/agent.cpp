#include "agent.h"
#include <WiFi.h>
#include "audio_out.h"
#include "camera.h"
#include "config.h"
#include "env.h"
#include "eyes_controller.h"
#include "mic_in.h"
#include "persona.h"
#include "settings.h"
#include "storage.h"
#include "wakeword.h"

namespace {
// The hardware this agent may touch. Each entry is a high-level action on a peripheral the firmware already owns;
// there is no raw GPIO access, so the pins used by the display, amp, mic, camera and SD card cannot be driven by the model.
constexpr const char* TOOLS = R"([
{"type":"function","function":{"name":"take_photo","description":"Take a picture with the camera and look at it. Use it whenever the user asks what you see, or asks you to take, show or send a picture.","parameters":{"type":"object","properties":{},"required":[]}}},
{"type":"function","function":{"name":"save_photo","description":"Take a picture and store it on the SD card.","parameters":{"type":"object","properties":{},"required":[]}}},
{"type":"function","function":{"name":"set_volume","description":"Set the speaker volume.","parameters":{"type":"object","properties":{"percent":{"type":"integer","minimum":0,"maximum":100,"description":"0 is silent, 100 is the maximum"}},"required":["percent"]}}},
{"type":"function","function":{"name":"set_voice_effect","description":"Turn the deep metallic TARS voice effect on or off.","parameters":{"type":"object","properties":{"enabled":{"type":"boolean"}},"required":["enabled"]}}},
{"type":"function","function":{"name":"set_wake_word","description":"Turn listening for the wake word 'Hey TARS' on or off. The push-to-talk button always works.","parameters":{"type":"object","properties":{"enabled":{"type":"boolean"}},"required":["enabled"]}}}
])";

// An older persona.txt on the card still carries the cloud output rules (camera "look" flag and a JSON "heard" field).
// Those would contradict the agent rules, so they are cut out; `persona reset` writes a clean file.
String stripCloudRules(String p) {
  int cam = p.indexOf("- You have a camera.");
  if (cam >= 0) {
    int end = p.indexOf('\n', cam);
    p.remove(cam, (end < 0 ? p.length() : end + 1) - cam);
  }
  int out = p.indexOf("Output:");
  if (out >= 0) p.remove(out);
  p.trim();
  return p;
}
}  // namespace

namespace Agent {
String system() {
  return stripCloudRules(Settings::persona()) + "\n\n" + AGENT_RULES;
}

const char* toolsJson() { return TOOLS; }

void snapshot(JsonObject out, const char* trigger) {
  out["trigger"] = trigger;
  out["uptime_s"] = millis() / 1000;
  out["wifi_rssi_dbm"] = WiFi.RSSI();
  out["free_heap_kb"] = ESP.getFreeHeap() / 1024;
  out["free_psram_kb"] = ESP.getFreePsram() / 1024;
  out["volume_percent"] = (int)lroundf(Audio::volume() * 100.0f);
  out["voice_effect"] = Audio::fxGet().on;
  out["wake_word_enabled"] = Wake::enabled();
  out["mic_level_percent"] = (int)lroundf(Mic::level() * 100.0f);
  out["button_pressed"] = digitalRead(PIN_BUTTON) == LOW;
  out["sd_card"] = Store::ready();
  out["camera_resolution"] = Camera::resolution();
  Env::Reading env;
  if (Env::get(env)) {
    out["temperature_c"] = roundf(env.temperatureC * 10) / 10;
    out["humidity_percent"] = roundf(env.humidityPct * 10) / 10;
    out["pressure_hpa"] = roundf(env.pressureHpa * 10) / 10;
    out["gas_resistance_kohm"] = roundf(env.gasKohm * 10) / 10;
  }
  char t[24];
  Store::timestampName(t, sizeof(t));
  out["clock"] = t;  // "YYYYMMDD_HHMMSS", or "up<seconds>" until NTP has the time
}

Outcome run(const String& name, JsonVariantConst args, bool silent) {
  Outcome o;
  if (name == "take_photo") {
    Eyes::set(Emotion::Scanning);
    if (!silent) Audio::play(Chord::Shutter);
    if (!Camera::capture(o.jpg, o.jpgLen)) {
      o.result = "the camera did not respond";
      return o;
    }
    o.ok = true;
    o.result = "picture taken, it is attached below";
  } else if (name == "save_photo") {
    if (!Store::ready()) { o.result = "there is no SD card"; return o; }
    const uint8_t* jpg;
    size_t len;
    if (!silent) Audio::play(Chord::Shutter);
    if (!Camera::capture(jpg, len)) { o.result = "the camera did not respond"; return o; }
    char stamp[24];
    Store::timestampName(stamp, sizeof(stamp));
    const String file = String(stamp) + "_" + Camera::resolution() + ".jpg";
    Store::replace((String("/tars/photos/") + file).c_str(), (const char*)jpg, len);
    Camera::release();
    Store::event("agent: photo saved %s (%u KB)", file.c_str(), (unsigned)(len / 1024));
    o.ok = true;
    o.result = String("saved to the SD card as ") + file;
  } else if (name == "set_volume") {
    if (!args["percent"].is<int>()) { o.result = "percent must be a whole number from 0 to 100"; return o; }
    const int pct = constrain(args["percent"].as<int>(), 0, 100);
    Audio::setVolume(pct / 100.0f);
    o.ok = true;
    o.result = String("volume is now ") + pct + " percent";
  } else if (name == "set_voice_effect") {
    if (!args["enabled"].is<bool>()) { o.result = "enabled must be true or false"; return o; }
    Audio::FxSettings f = Audio::fxGet();
    f.on = args["enabled"].as<bool>();
    Audio::fxSet(f);
    o.ok = true;
    o.result = String("voice effect is now ") + (f.on ? "on" : "off");
  } else if (name == "set_wake_word") {
    if (!args["enabled"].is<bool>()) { o.result = "enabled must be true or false"; return o; }
    Wake::setEnabled(args["enabled"].as<bool>());
    o.ok = true;
    o.result = String("wake word listening is now ") + (Wake::enabled() ? "on" : "off");
  } else {
    o.result = String("unknown tool ") + name;
  }
  Store::event("agent: %s -> %s: %s", name.c_str(), o.ok ? "ok" : "FAILED", o.result.c_str());
  return o;
}
}  // namespace Agent
