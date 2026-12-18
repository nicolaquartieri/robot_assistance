#include "settings.h"
#include <ArduinoJson.h>
#include "audio_out.h"
#include "brain.h"
#include "config.h"
#include "persona.h"
#include "storage.h"
#include "wakeword.h"
#include "web.h"
#include "camera.h"

namespace {
constexpr const char* CONFIG = "/tars/config.json";
constexpr const char* PERSONA_FILE = "/tars/persona.txt";
constexpr size_t PERSONA_MAX = 12 * 1024;

SemaphoreHandle_t lock = nullptr;
char* personaCur = nullptr;   // PSRAM copy of persona.txt, nullptr = compiled default
char* personaNext = nullptr;  // freshly read, waiting for the brain task to pick it up
bool personaPending = false;

void ensureLock() {
  if (!lock) lock = xSemaphoreCreateMutex();
}

}  // namespace

namespace Settings {
bool save() {
  if (!Store::ready()) { Serial.println("SD: no card, nothing saved"); return false; }
  JsonDocument d;
  d["volume"] = Audio::volume();
  const Audio::FxSettings f = Audio::fxGet();
  d["fx"]["on"] = f.on;
  d["fx"]["pitch"] = f.pitch;
  d["fx"]["hp"] = f.hp;
  d["fx"]["lp"] = f.lp;
  d["fx"]["ring"] = f.ring;
  d["fx"]["ringhz"] = f.ringHz;
  d["fx"]["drive"] = f.drive;
  d["wake"]["cutoff"] = Wake::getCutoff();
  d["wake"]["window"] = Wake::getWindow();
  d["wake"]["gain"] = Wake::getGain();
  String model, voice;
  uint32_t rate;
  Brain::getTts(model, rate, voice);
  d["tts"]["model"] = model;
  d["tts"]["rate"] = rate;
  d["tts"]["voice"] = voice;
  d["history_turns"] = Brain::historyTurns();
  String lurl;
  Brain::getLocalServer(lurl);
  d["brain"]["backend"] = Brain::local() ? "local" : "cloud";
  d["brain"]["local_url"] = lurl;
  d["tz_offset_min"] = Store::tzOffsetMin();
  d["log"]["conversations"] = Store::conversationLog();
  d["log"]["max_kb"] = Store::logMaxKb();
  d["camera"]["resolution"] = Camera::resolution();
  d["camera"]["quality"] = Camera::quality();
  d["camera"]["vflip"] = Camera::vflip();
  d["camera"]["hmirror"] = Camera::hmirror();
  d["web"]["enabled"] = Web::enabled();
  String out;
  serializeJsonPretty(d, out);
  const bool onCard = Store::replaceVerified(CONFIG, out.c_str(), out.length());  // read back from the card before saying "saved"
  Serial.println(onCard ? "settings: saved to /tars/config.json" : "settings: NOT saved, /tars/config.json on the card does not match");
  return onCard;
}

void load() {
  ensureLock();
  if (!Store::ready()) return;
  size_t len;
  char* txt = Store::read(CONFIG, len);
  if (!txt) {  // first run: write the current defaults so there is a file to edit
    Serial.println("settings: no config.json yet, writing the defaults");
    save();
    return;
  }
  JsonDocument d;
  const DeserializationError err = deserializeJson(d, txt);
  free(txt);
  if (err) {
    Serial.printf("settings: config.json is not valid JSON (%s), keeping the defaults\n", err.c_str());
    Store::event("settings: config.json invalid (%s), using defaults", err.c_str());
    return;
  }
  if (!d["volume"].isNull()) Audio::setVolume(d["volume"]);
  Audio::FxSettings f = Audio::fxGet();
  f.on = d["fx"]["on"] | f.on;
  f.pitch = d["fx"]["pitch"] | f.pitch;
  f.hp = d["fx"]["hp"] | f.hp;
  f.lp = d["fx"]["lp"] | f.lp;
  f.ring = d["fx"]["ring"] | f.ring;
  f.ringHz = d["fx"]["ringhz"] | f.ringHz;
  f.drive = d["fx"]["drive"] | f.drive;
  Audio::fxSet(f);
  Wake::setCutoff(d["wake"]["cutoff"] | Wake::getCutoff());
  Wake::setWindow(d["wake"]["window"] | Wake::getWindow());
  Wake::setGain(d["wake"]["gain"] | Wake::getGain());
  String model, voice;
  uint32_t rate;
  Brain::getTts(model, rate, voice);
  Brain::setTts(String(d["tts"]["model"] | model.c_str()), d["tts"]["rate"] | rate, String(d["tts"]["voice"] | voice.c_str()));
  Brain::setHistoryTurns(d["history_turns"] | Brain::historyTurns());
  {
    String lurl;
    Brain::getLocalServer(lurl);
    const String saved = String(d["brain"]["local_url"] | lurl.c_str());
    if (saved.indexOf(":11434") >= 0) Serial.println("settings: brain.local_url still points at Ollama (port 11434); using the TARS server address instead");
    else Brain::setLocalServer(saved);
    if (!d["brain"]["backend"].isNull()) Brain::setLocal(String(d["brain"]["backend"].as<const char*>()) != "cloud");
  }
  Store::setTzOffsetMin(d["tz_offset_min"] | Store::tzOffsetMin());
  Store::setConversationLog(d["log"]["conversations"] | Store::conversationLog());
  Store::setLogMaxKb(d["log"]["max_kb"] | Store::logMaxKb());
  if (!d["camera"]["resolution"].isNull()) Camera::setResolution(String(d["camera"]["resolution"].as<const char*>()));
  Camera::setQuality(d["camera"]["quality"] | Camera::quality());
  Camera::setOrientation(d["camera"]["vflip"] | Camera::vflip(), d["camera"]["hmirror"] | Camera::hmirror());
  Web::setEnabled(d["web"]["enabled"] | Web::enabled());
  Serial.println("settings: loaded /tars/config.json");
}

const char* persona() { return personaCur ? personaCur : PERSONA; }

bool reloadPersona() {
  ensureLock();
  if (!Store::ready()) return false;
  size_t len;
  char* txt = Store::read(PERSONA_FILE, len);
  if (!txt) {  // first run: write the compiled persona as a working copy to edit
    const bool onCard = Store::replaceVerified(PERSONA_FILE, PERSONA, strlen(PERSONA));
    Serial.println(onCard ? "settings: wrote /tars/persona.txt from the built-in persona" : "settings: could NOT write /tars/persona.txt");
    return true;  // the compiled persona stays active either way
  }
  if (len < 40 || len > PERSONA_MAX) {
    Serial.printf("settings: persona.txt is %u bytes (need 40..%u), keeping the current persona\n", (unsigned)len, (unsigned)PERSONA_MAX);
    free(txt);
    return false;
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  free(personaNext);
  personaNext = txt;
  personaPending = true;
  xSemaphoreGive(lock);
  Serial.printf("settings: persona.txt loaded (%u bytes), active from the next request\n", (unsigned)len);
  Store::event("persona: loaded persona.txt (%u bytes)", (unsigned)len);
  return true;
}

bool resetPersona() {
  if (!Store::ready()) return false;
  const bool onCard = Store::replaceVerified(PERSONA_FILE, PERSONA, strlen(PERSONA));
  if (!onCard) return false;  // the file on the card would still hold the old text and come back at the next boot
  ensureLock();
  xSemaphoreTake(lock, portMAX_DELAY);
  free(personaNext);
  personaNext = nullptr;
  personaPending = true;  // next == nullptr: fall back to the compiled default
  xSemaphoreGive(lock);
  Serial.println("settings: persona.txt reset to the built-in persona");
  Store::event("persona: reset to built-in");
  return true;
}

void applyPending() {
  if (!personaPending) return;
  xSemaphoreTake(lock, portMAX_DELAY);
  char* old = personaCur;
  personaCur = personaNext;
  personaNext = nullptr;
  personaPending = false;
  xSemaphoreGive(lock);
  free(old);
}
}  // namespace Settings
