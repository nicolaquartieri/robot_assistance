#include "agent.h"
#include <WiFi.h>
#include "audio_out.h"
#include "camera.h"
#include "config.h"
#include "env.h"
#include "eyes_controller.h"
#include "mic_in.h"
#include "persona.h"
#include "rules.h"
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
{"type":"function","function":{"name":"create_rule","description":"Create an automation rule that the robot runs by itself from now on, even when the Mac is off. Use it when the user asks to be warned, alerted or notified when something happens, or to do something automatically when a sensor crosses a value. Always give one 'alert' action for warnings (speaks and sends a Telegram message).","parameters":{"type":"object","properties":{"name":{"type":"string","description":"short name with letters, digits, - or _, for example warm_room"},"source":{"type":"string","enum":["temperature","humidity","pressure","gas","mic","rssi","heap","button","event"],"description":"what to watch: temperature in C, humidity in percent, pressure in hPa, gas resistance in kOhm, mic level in percent, wifi rssi in dBm, free heap in KB, button, or event = minutes until the next calendar event, for reminders use op <= with the minutes before, e.g. 10, and put {event} in the text to say the meeting title"},"op":{"type":"string","enum":[">","<",">=","<=","==","!="]},"value":{"type":"number","description":"the threshold in the unit of the source"},"for_seconds":{"type":"integer","minimum":0,"description":"the condition must hold this many seconds before the rule fires, 0 = at once"},"cooldown_seconds":{"type":"integer","minimum":0,"description":"minimum seconds between two alerts, default 60"},"between_from":{"type":"string","description":"optional start of a daily time window, HH:MM"},"between_to":{"type":"string","description":"optional end of the daily time window, HH:MM"},"actions":{"type":"array","maxItems":3,"items":{"type":"object","properties":{"type":{"type":"string","enum":["alert","say","telegram","chime","emo","volume","photo","log"],"description":"alert = speak and send Telegram, say = speak only (Telegram if it cannot), telegram = message only, chime/emo take a name, volume takes 0-100, photo saves a picture to the SD card"},"text":{"type":"string","description":"the message to say or send, or the chime, emotion or volume value"}},"required":["type"]}}},"required":["source","op","value","actions"]}}},
{"type":"function","function":{"name":"list_rules","description":"List the automation rules that are set up.","parameters":{"type":"object","properties":{},"required":[]}}},
{"type":"function","function":{"name":"delete_rule","description":"Delete an automation rule.","parameters":{"type":"object","properties":{"name":{"type":"string","description":"the rule's name"}},"required":["name"]}}},
{"type":"function","function":{"name":"set_rule_enabled","description":"Turn an automation rule on or off without deleting it.","parameters":{"type":"object","properties":{"name":{"type":"string"},"enabled":{"type":"boolean"}},"required":["name","enabled"]}}},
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
  if (Rules::count()) Rules::snapshot(out["rules"].to<JsonArray>());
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
    const String path = String("/tars/photos/") + file;
    const bool onCard = Store::replaceVerified(path.c_str(), (const char*)jpg, len);  // read back from the card before saying "saved"
    Camera::release();
    if (!onCard) { o.result = "the photo could not be written to the SD card"; return o; }
    Store::event("agent: photo saved %s (%u KB)", file.c_str(), (unsigned)(len / 1024));
    o.ok = true;
    o.result = String("saved to the SD card as ") + file;
  } else if (name == "set_volume") {
    if (!args["percent"].is<int>()) { o.result = "percent must be a whole number from 0 to 100"; return o; }
    const int pct = constrain(args["percent"].as<int>(), 0, 100);
    Audio::setVolume(pct / 100.0f);
    const int applied = (int)lroundf(Audio::volume() * 100.0f);  // report what the audio code really holds, not what was asked
    o.ok = abs(applied - pct) <= 1;
    o.result = o.ok ? String("volume is now ") + applied + " percent" : String("the volume did not change as asked: it is ") + applied + " percent, not " + pct;
    Store::event("verify: volume asked %d, applied %d", pct, applied);
  } else if (name == "set_voice_effect") {
    if (!args["enabled"].is<bool>()) { o.result = "enabled must be true or false"; return o; }
    Audio::FxSettings f = Audio::fxGet();
    const bool want = args["enabled"].as<bool>();
    f.on = want;
    Audio::fxSet(f);
    const bool now = Audio::fxGet().on;  // read back
    o.ok = now == want;
    o.result = o.ok ? String("voice effect is now ") + (now ? "on" : "off") : String("the voice effect did not change: it is still ") + (now ? "on" : "off");
    Store::event("verify: voice effect asked %s, is %s", want ? "on" : "off", now ? "on" : "off");
  } else if (name == "set_wake_word") {
    if (!args["enabled"].is<bool>()) { o.result = "enabled must be true or false"; return o; }
    Wake::setEnabled(args["enabled"].as<bool>());
    o.ok = true;
    o.result = String("wake word listening is now ") + (Wake::enabled() ? "on" : "off");
  } else if (name == "create_rule") {
    o.ok = Rules::createFromJson(args, o.result);
  } else if (name == "list_rules") {
    o.ok = true;
    o.result = Rules::summary();
  } else if (name == "delete_rule") {
    o.ok = Rules::removeRule(args["name"] | "", o.result);
  } else if (name == "set_rule_enabled") {
    if (!args["enabled"].is<bool>()) { o.result = "enabled must be true or false"; return o; }
    o.ok = Rules::setEnabled(args["name"] | "", args["enabled"].as<bool>(), o.result);
  } else {
    o.result = String("unknown tool ") + name;
  }
  Store::event("agent: %s -> %s: %s", name.c_str(), o.ok ? "ok" : "FAILED", o.result.c_str());
  return o;
}
}  // namespace Agent
