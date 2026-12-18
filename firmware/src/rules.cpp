#include "rules.h"
#include <ArduinoJson.h>
#include <WiFi.h>
#include <math.h>
#include <time.h>
#include "agenda.h"
#include "agent.h"
#include "audio_out.h"
#include "brain.h"
#include "config.h"
#include "env.h"
#include "eyes_controller.h"
#include "mic_in.h"
#include "storage.h"
#include "telegram.h"

namespace {
constexpr const char* FILE_PATH = "/tars/rules.json";
constexpr int MAX_RULES = 16;
constexpr int MAX_ACTIONS = 3;
constexpr int NAME_LEN = 24;
constexpr int ARG_LEN = 96;
constexpr uint32_t EVAL_MS = 500;
constexpr uint32_t GAS_WARMUP_MS = 30UL * 60UL * 1000UL;

enum Src : uint8_t { Temperature, Humidity, Pressure, Gas, MicLevel, Rssi, Heap, Button, Event, SrcCount };
struct SrcDef { const char* name; const char* unit; };
const SrcDef SRC[SrcCount] = {{"temperature", "C"}, {"humidity", "%"}, {"pressure", "hPa"}, {"gas", "kOhm"},
                              {"mic", "%"},         {"rssi", "dBm"},   {"heap", "KB"},     {"button", ""},   {"event", "min"}};

enum Op : uint8_t { Gt, Lt, Ge, Le, Eq, Ne, OpCount };
const char* const OPS[OpCount] = {">", "<", ">=", "<=", "==", "!="};

enum Kind : uint8_t { Chime, Emo, Volume, Photo, Say, Alert, Telegram_, LogLine, KindCount };
const char* const KINDS[KindCount] = {"chime", "emo", "volume", "photo", "say", "alert", "telegram", "log"};

struct Action {
  Kind kind;
  char arg[ARG_LEN];
};

struct Rule {
  char name[NAME_LEN];
  bool enabled;
  Src src;
  Op op;
  float value;
  float hyst;           // band that keeps the condition true once it is, so a value hovering at the threshold does not flap
  bool hasWindow;
  uint16_t winFrom, winTo;  // minutes since local midnight; the window may wrap past midnight
  uint16_t forS;        // the condition must hold this long before the rule fires
  uint16_t coolS;       // minimum time between two firings
  uint8_t nAct;
  Action act[MAX_ACTIONS];
  // runtime state (not saved)
  bool condTrue, armed;
  uint32_t trueSince, lastFire, fires;
  uint32_t evKey;       // event source: start time of the meeting being tracked, so each meeting fires on its own
};

Rule rules[MAX_RULES];
int nRules = 0;
SemaphoreHandle_t lock = nullptr;

// ---- sources -------------------------------------------------------------------------------------------------------
bool readSrc(Src s, float& v) {
  Env::Reading e;
  switch (s) {
    case Temperature: if (!Env::get(e)) return false; v = e.temperatureC; return true;
    case Humidity:    if (!Env::get(e)) return false; v = e.humidityPct; return true;
    case Pressure:    if (!Env::get(e)) return false; v = e.pressureHpa; return true;
    case Gas:         if (!Env::get(e)) return false; v = e.gasKohm; return true;
    case MicLevel:    v = Mic::level() * 100.0f; return true;
    case Rssi:        if (WiFi.status() != WL_CONNECTED) return false; v = WiFi.RSSI(); return true;
    case Heap:        v = ESP.getFreeHeap() / 1024.0f; return true;
    case Button:      v = digitalRead(PIN_BUTTON) == LOW ? 1.0f : 0.0f; return true;
    case Event:       { uint32_t k; return Agenda::next(v, k); }  // minutes until the next calendar event
    default: return false;
  }
}

bool parseSrc(String s, Src& out) {
  s.toLowerCase();
  if (s == "temp") s = "temperature";
  if (s == "hum") s = "humidity";
  for (int i = 0; i < SrcCount; i++) if (s == SRC[i].name) { out = (Src)i; return true; }
  return false;
}

bool parseOp(const String& s, Op& out) {
  for (int i = 0; i < OpCount; i++) if (s == OPS[i]) { out = (Op)i; return true; }
  return false;
}

bool parseNumber(const String& s, float& out) {
  if (s.isEmpty()) return false;
  char* end = nullptr;
  const float f = strtof(s.c_str(), &end);
  if (!end || *end != '\0' || !isfinite(f)) return false;
  out = f;
  return true;
}

bool parseClock(const String& s, uint16_t& minutes) {  // "HH:MM"
  const int c = s.indexOf(':');
  if (c < 1) return false;
  const int h = s.substring(0, c).toInt(), m = s.substring(c + 1).toInt();
  if (h < 0 || h > 23 || m < 0 || m > 59) return false;
  minutes = h * 60 + m;
  return true;
}

String clockText(uint16_t m) {
  char b[8];
  snprintf(b, sizeof(b), "%02u:%02u", m / 60, m % 60);
  return b;
}

// Minutes since local midnight, or -1 until NTP has the time.
int nowMinutes() {
  const time_t now = time(nullptr);
  if (now < 1700000000) return -1;
  const time_t local = now + (time_t)Store::tzOffsetMin() * 60;
  return (int)((local / 60) % 1440);
}

bool inWindow(const Rule& r) {
  const int m = nowMinutes();
  if (m < 0) return false;  // a time-limited rule never fires on a guess
  return r.winFrom <= r.winTo ? (m >= r.winFrom && m < r.winTo) : (m >= r.winFrom || m < r.winTo);
}

bool compare(Op op, float a, float b) {
  switch (op) {
    case Gt: return a > b;
    case Lt: return a < b;
    case Ge: return a >= b;
    case Le: return a <= b;
    case Eq: return fabsf(a - b) < 0.0005f;
    case Ne: return fabsf(a - b) >= 0.0005f;
    default: return false;
  }
}

// Once the condition is true it stays true until the value is `hyst` past the threshold.
bool holds(const Rule& r, float v) {
  switch (r.op) {
    case Gt: return v > r.value - r.hyst;
    case Ge: return v >= r.value - r.hyst;
    case Lt: return v < r.value + r.hyst;
    case Le: return v <= r.value + r.hyst;
    default: return compare(r.op, v, r.value);
  }
}

String valueText(float v, Src s) {
  char b[24];
  if (s == Button) return v > 0.5f ? "pressed" : "released";
  snprintf(b, sizeof(b), "%.1f %s", v, SRC[s].unit);
  return String(b);
}

String describe(const Rule& r) {
  String t = String(SRC[r.src].name) + " " + OPS[r.op] + " " + (r.src == Button ? String(r.value > 0.5f ? "pressed" : "released") : String(r.value, 1));
  if (r.hasWindow) t += " between " + clockText(r.winFrom) + "-" + clockText(r.winTo);
  if (r.forS) t += " for " + String(r.forS) + " s";
  t += ", cooldown " + String(r.coolS) + " s";
  return t;
}

// ---- persistence ---------------------------------------------------------------------------------------------------
Store::Written lastSave;

void save() {  // caller holds the lock
  if (!Store::ready()) return;
  JsonDocument d;
  JsonArray arr = d["rules"].to<JsonArray>();
  for (int i = 0; i < nRules; i++) {
    const Rule& r = rules[i];
    JsonObject o = arr.add<JsonObject>();
    o["name"] = r.name;
    o["on"] = r.enabled;
    JsonObject w = o["when"].to<JsonObject>();
    w["src"] = SRC[r.src].name;
    w["op"] = OPS[r.op];
    w["value"] = r.value;
    w["hyst"] = r.hyst;
    if (r.hasWindow) {
      JsonArray b = o["between"].to<JsonArray>();
      b.add(clockText(r.winFrom));
      b.add(clockText(r.winTo));
    }
    o["for"] = r.forS;
    o["cool"] = r.coolS;
    JsonArray a = o["do"].to<JsonArray>();
    for (int k = 0; k < r.nAct; k++) {
      JsonObject ao = a.add<JsonObject>();
      ao["a"] = KINDS[r.act[k].kind];
      if (r.act[k].arg[0]) ao["v"] = r.act[k].arg;
    }
  }
  String out;
  serializeJsonPretty(d, out);
  lastSave = Store::replaceTracked(FILE_PATH, out);
}

// Self-check, called after the lock is released: is the file on the card what save() just wrote? Without a card there is
// nothing to check (the callers already say so).
bool persisted() { return !Store::ready() || Store::verify(FILE_PATH, lastSave); }

bool validName(const String& n) {
  if (n.isEmpty() || n.length() >= NAME_LEN) return false;
  for (size_t i = 0; i < n.length(); i++) {
    const char c = n[i];
    if (!(isalnum((unsigned char)c) || c == '_' || c == '-')) return false;
  }
  return true;
}

int findRule(const String& which) {  // 1-based number or name; -1 = none. Caller holds the lock.
  if (which.isEmpty()) return -1;
  bool digits = true;
  for (size_t i = 0; i < which.length(); i++) if (!isdigit((unsigned char)which[i])) digits = false;
  if (digits) {
    const int n = which.toInt();
    return (n >= 1 && n <= nRules) ? n - 1 : -1;
  }
  for (int i = 0; i < nRules; i++) if (which.equalsIgnoreCase(rules[i].name)) return i;
  return -1;
}

// Checks one action and fills it in. On failure `err` says what is wrong.
bool makeAction(const String& kindName, const String& arg, Action& a, String& err) {
  Kind k = KindCount;
  for (int i = 0; i < KindCount; i++) if (kindName.equalsIgnoreCase(KINDS[i])) k = (Kind)i;
  if (k == KindCount) { err = "unknown action '" + kindName + "', use: chime emo volume photo say alert telegram log"; return false; }
  if (arg.length() >= ARG_LEN) { err = "action text is too long (max 95 characters)"; return false; }
  Chord c;
  Emotion e;
  float v;
  switch (k) {
    case Chime:   if (!Audio::parse(arg, c)) { err = "unknown chime, see: chord list"; return false; } break;
    case Emo:     if (!Eyes::parse(arg, e)) { err = "unknown emotion, see: emo list"; return false; } break;
    case Volume:  if (!parseNumber(arg, v) || v < 0 || v > 100) { err = "volume needs a number from 0 to 100"; return false; } break;
    case Say: case Alert: case Telegram_: case LogLine:
      if (arg.isEmpty()) { err = String(KINDS[k]) + " needs a text"; return false; }
      break;
    default: break;
  }
  a.kind = k;
  strlcpy(a.arg, arg.c_str(), ARG_LEN);
  return true;
}

void load() {
  if (!Store::ready()) { Serial.println("rules: no SD card, rules will not survive a reboot"); return; }
  size_t len = 0;
  char* txt = Store::read(FILE_PATH, len);
  if (!txt) { Serial.println("rules: no rules.json yet"); return; }
  JsonDocument d;
  const DeserializationError err = deserializeJson(d, txt, len);
  free(txt);
  if (err) {
    Serial.printf("rules: rules.json is not valid JSON (%s), starting with no rules\n", err.c_str());
    Store::event("rules: rules.json invalid (%s)", err.c_str());
    return;
  }
  int skipped = 0;
  for (JsonObject o : d["rules"].as<JsonArray>()) {
    if (nRules >= MAX_RULES) { skipped++; continue; }
    Rule r = {};
    const String name = o["name"] | "";
    Src s;
    Op op;
    float value;
    if (!validName(name) || !parseSrc(o["when"]["src"] | "", s) || !parseOp(o["when"]["op"] | "", op) || !o["when"]["value"].is<float>()) { skipped++; continue; }
    value = o["when"]["value"];
    strlcpy(r.name, name.c_str(), NAME_LEN);
    r.enabled = o["on"] | true;
    r.src = s; r.op = op; r.value = value;
    r.hyst = max(0.0f, (float)(o["when"]["hyst"] | 0.0f));
    JsonArrayConst b = o["between"];
    if (b.size() == 2) {
      String f = b[0] | "", t = b[1] | "";
      r.hasWindow = parseClock(f, r.winFrom) && parseClock(t, r.winTo);
    }
    r.forS = constrain((int)(o["for"] | 0), 0, 65535);
    r.coolS = constrain((int)(o["cool"] | 60), 0, 65535);
    for (JsonObject ao : o["do"].as<JsonArray>()) {
      if (r.nAct >= MAX_ACTIONS) break;
      String e;
      if (makeAction(ao["a"] | "", ao["v"] | "", r.act[r.nAct], e)) r.nAct++;
    }
    if (r.nAct == 0) { skipped++; continue; }
    r.armed = true;
    rules[nRules++] = r;
  }
  Serial.printf("rules: %d loaded%s\n", nRules, skipped ? " (some entries were skipped as invalid)" : "");
  if (skipped) Store::event("rules: %d invalid entries skipped", skipped);
}

// ---- actions -------------------------------------------------------------------------------------------------------
// Runs on the brain task if the spoken alert fails (the Mac is off, TTS error): the text still reaches the phone.
void onSpeechFailed(const String& text, Emotion, bool, const uint8_t*, size_t) {
  if (!Telegram::notify(text)) Store::event("rules: speech failed and Telegram is unavailable: %s", text.c_str());
}

// "{event}" in a message becomes the title of the next calendar event (only meaningful for the event source).
String expand(const char* text) {
  String t = text;
  if (t.indexOf("{event}") >= 0) t.replace("{event}", Agenda::nextTitle());
  return t;
}

void runAction(const Rule& r, const Action& a) {
  Chord c;
  Emotion e;
  const String msg = expand(a.arg);
  switch (a.kind) {
    case Chime: if (Audio::parse(a.arg, c)) Audio::play(c); break;
    case Emo:   if (Eyes::parse(a.arg, e)) Eyes::set(e); break;
    case Volume: Audio::setVolume(constrain(String(a.arg).toFloat(), 0.0f, 100.0f) / 100.0f); break;
    case Photo: Agent::run("save_photo", JsonVariantConst(), true); break;
    case LogLine: Store::event("rule %s: %s", r.name, msg.c_str()); break;
    case Telegram_:
      if (!Telegram::notify(String("[") + r.name + "] " + msg)) Store::event("rules: %s could not send to Telegram", r.name);
      break;
    case Alert:  // both channels: the phone always gets it, the speaker too when TARS is free
      if (!Telegram::notify(String("[") + r.name + "] " + msg)) Store::event("rules: %s could not send to Telegram", r.name);
      Brain::sayNotify(msg, onSpeechFailed);
      break;
    case Say:    // speech first; Telegram takes over when TARS cannot speak (busy, WiFi down, Mac unreachable)
      if (!Brain::sayNotify(msg, onSpeechFailed)) onSpeechFailed(String("[") + r.name + "] " + msg, Emotion::Neutral, false, nullptr, 0);
      break;
    default: break;
  }
}

void fire(const Rule& r, const char* why) {
  Serial.printf("rule %s: fired (%s)\n", r.name, why);
  Store::event("rule %s fired: %s", r.name, why);
  for (int i = 0; i < r.nAct; i++) runAction(r, r.act[i]);
}

void evaluate() {
  struct Fire { int idx; char name[NAME_LEN]; char why[40]; };  // small: a full Rule copy per entry would not fit the task stack
  Fire fires[MAX_RULES];
  int nFire = 0;
  const uint32_t now = millis();
  xSemaphoreTake(lock, portMAX_DELAY);
  for (int i = 0; i < nRules; i++) {
    Rule& r = rules[i];
    if (!r.enabled) { r.condTrue = false; r.armed = true; continue; }
    if (r.src == Event) {  // a different meeting is next: start over, so back-to-back meetings each get their reminder
      float m;
      uint32_t k = 0;
      Agenda::next(m, k);
      if (k != r.evKey) { r.evKey = k; r.condTrue = false; r.armed = true; r.lastFire = 0; }
    }
    float v = 0;
    const bool have = readSrc(r.src, v);
    bool cond = have && (compare(r.op, v, r.value) || (r.condTrue && holds(r, v)));
    if (cond && r.hasWindow && !inWindow(r)) cond = false;
    if (!cond) { r.condTrue = false; r.armed = true; continue; }
    if (!r.condTrue) { r.condTrue = true; r.trueSince = now; }
    const bool held = now - r.trueSince >= (uint32_t)r.forS * 1000;
    const bool cooled = r.lastFire == 0 || now - r.lastFire >= (uint32_t)r.coolS * 1000;
    if (r.armed && held && cooled) {
      r.armed = false;  // fires once per episode: the condition has to clear before it can fire again
      r.lastFire = now;
      r.fires++;
      Fire& f = fires[nFire++];
      f.idx = i;
      strlcpy(f.name, r.name, NAME_LEN);
      snprintf(f.why, sizeof(f.why), "%s is %s", SRC[r.src].name, valueText(v, r.src).c_str());
    }
  }
  xSemaphoreGive(lock);
  for (int i = 0; i < nFire; i++) {  // one rule at a time, outside the lock: actions can take a while
    Rule copy;
    bool ok = false;
    xSemaphoreTake(lock, portMAX_DELAY);
    if (fires[i].idx < nRules && !strcmp(rules[fires[i].idx].name, fires[i].name)) { copy = rules[fires[i].idx]; ok = true; }  // it may have been deleted meanwhile
    xSemaphoreGive(lock);
    if (ok) fire(copy, fires[i].why);
  }
}

void ruleTask(void*) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(EVAL_MS));
    evaluate();
  }
}

// ---- serial command ------------------------------------------------------------------------------------------------
int split(const String& s, String* out, int max) {
  int n = 0, i = 0;
  const int len = s.length();
  while (i < len && n < max) {
    while (i < len && s[i] == ' ') i++;
    if (i >= len) break;
    int j = i;
    while (j < len && s[j] != ' ') j++;
    out[n++] = s.substring(i, j);
    i = j;
  }
  return n;
}

String spaceOperators(const String& s) {  // "humidity>70" -> "humidity > 70"
  auto isOp = [](char c) { return c == '<' || c == '>' || c == '=' || c == '!'; };
  String o;
  for (size_t i = 0; i < s.length(); i++) {
    const char c = s[i];
    if (isOp(c) && i > 0 && !isOp(s[i - 1]) && s[i - 1] != ' ') o += ' ';
    o += c;
    if (isOp(c) && i + 1 < s.length() && !isOp(s[i + 1]) && s[i + 1] != ' ') o += ' ';
  }
  return o;
}

void usage() {
  Serial.println("rule list | rule sources\n"
                 "rule add [name=<n>] <source> <op> <value> [hyst <h>] [between HH:MM HH:MM] [for <s>] [cool <s>] do <action> [| <action> ...]\n"
                 "rule on|off|del|test <number or name> | rule clear\n"
                 "ops: > < >= <= == !=   actions: chime <name> | emo <name> | volume <0-100> | photo | say <text> | alert <text> | telegram <text> | log <text>\n"
                 "example: rule add name=humid humidity > 70 for 30 cool 600 do chime surprised | alert Humidity is above 70 percent");
}

void listRules() {
  xSemaphoreTake(lock, portMAX_DELAY);
  if (!nRules) Serial.println("rules: none (rule add ... to create one)");
  for (int i = 0; i < nRules; i++) {
    const Rule& r = rules[i];
    float v;
    const bool have = readSrc(r.src, v);
    Serial.printf("%d. %s [%s] %s | now %s | fired %lu times", i + 1, r.name, r.enabled ? "on" : "off", describe(r).c_str(),
                  have ? valueText(v, r.src).c_str() : "no reading", (unsigned long)r.fires);
    if (r.lastFire) Serial.printf(", last %lu s ago", (unsigned long)((millis() - r.lastFire) / 1000));
    Serial.println();
    for (int k = 0; k < r.nAct; k++) Serial.printf("     do %s%s%s\n", KINDS[r.act[k].kind], r.act[k].arg[0] ? " " : "", r.act[k].arg);
  }
  xSemaphoreGive(lock);
}

// Adds a finished rule: unique name (or the first free "ruleN"), the 16-rule limit, then saves it. `msg` says what happened.
bool commit(Rule& r, String& msg) {
  xSemaphoreTake(lock, portMAX_DELAY);
  if (nRules >= MAX_RULES) { xSemaphoreGive(lock); msg = String("rule: the limit is ") + MAX_RULES + " rules, delete one first"; return false; }
  if (!r.name[0]) {
    for (int k = 1; !r.name[0]; k++) {
      const String cand = String("rule") + k;
      bool used = false;
      for (int j = 0; j < nRules; j++) if (cand.equalsIgnoreCase(rules[j].name)) used = true;
      if (!used) strlcpy(r.name, cand.c_str(), NAME_LEN);
    }
  } else {
    for (int j = 0; j < nRules; j++) {
      if (String(r.name).equalsIgnoreCase(rules[j].name)) { xSemaphoreGive(lock); msg = "rule: that name is already used"; return false; }
    }
  }
  rules[nRules++] = r;
  save();
  xSemaphoreGive(lock);
  Store::event("rule added: %s: %s", r.name, describe(r).c_str());
  msg = String("rule ") + r.name + " added: " + describe(r);
  if (!Store::ready()) msg += ". Note: no SD card, this rule is lost at reboot";
  else if (!persisted()) msg += ". WARNING: it is active now but could NOT be saved to the SD card, so it will be lost at reboot";
  if (r.src == Gas && millis() < GAS_WARMUP_MS) msg += ". Note: the gas reading is still settling (20-30 minutes after boot), the threshold may be off";
  if (r.hasWindow && nowMinutes() < 0) msg += ". Note: the clock is not set yet (no NTP), this rule will not fire until it is";
  return true;
}

void addRule(const String& spec) {
  int doAt = spec.indexOf(" do ");
  if (doAt < 0) { Serial.println("rule: missing ' do <action>'"); return; }
  String leftRaw = spec.substring(0, doAt);
  leftRaw.trim();
  String nameTok;  // "name=x" is taken out first: the operator spacing below would split its '='
  if (leftRaw.startsWith("name=")) {
    int e = leftRaw.indexOf(' ');
    nameTok = leftRaw.substring(0, e < 0 ? leftRaw.length() : e);
    leftRaw = e < 0 ? String() : leftRaw.substring(e + 1);
  }
  const String left = spaceOperators(leftRaw);
  String right = spec.substring(doAt + 4);
  right.trim();

  String t[16];
  const int n = split(left, t, 16);
  int i = 0;
  Rule r = {};
  r.coolS = 60;
  r.armed = true;
  r.enabled = true;
  if (!nameTok.isEmpty()) {
    const String nm = nameTok.substring(5);
    if (!validName(nm)) { Serial.println("rule: name must be 1-23 characters of letters, digits, _ or -"); return; }
    strlcpy(r.name, nm.c_str(), NAME_LEN);
  }
  if (n - i < 3) { Serial.println("rule: need <source> <op> <value>"); return; }
  Serial.println(t[i] + " : " + r.src);
  if (!parseSrc(t[i], r.src)) { Serial.println("rule: unknown source, see: rule sources"); return; }
  if (!parseOp(t[i + 1], r.op)) { Serial.println("rule: unknown operator, use > < >= <= == !="); return; }
  if (r.src == Button) {
    String w = t[i + 2];
    w.toLowerCase();
    if (w == "pressed") r.value = 1; else if (w == "released") r.value = 0;
    else if (!parseNumber(w, r.value)) { Serial.println("rule: button compares with pressed or released"); return; }
  } else if (!parseNumber(t[i + 2], r.value)) { Serial.println("rule: the value must be a number"); return; }
  i += 3;
  r.hyst = max(fabsf(r.value) * 0.02f, 0.1f);
  while (i < n) {
    float f;
    if (t[i] == "hyst" && i + 1 < n && parseNumber(t[i + 1], f) && f >= 0) { r.hyst = f; i += 2; }
    else if (t[i] == "for" && i + 1 < n && parseNumber(t[i + 1], f) && f >= 0 && f <= 86400) { r.forS = (uint16_t)min(f, 65535.0f); i += 2; }
    else if (t[i] == "cool" && i + 1 < n && parseNumber(t[i + 1], f) && f >= 0 && f <= 86400) { r.coolS = (uint16_t)min(f, 65535.0f); i += 2; }
    else if (t[i] == "between" && i + 2 < n && parseClock(t[i + 1], r.winFrom) && parseClock(t[i + 2], r.winTo)) { r.hasWindow = true; i += 3; }
    else { Serial.printf("rule: cannot understand '%s'\n", t[i].c_str()); return; }
  }

  int pos = 0;
  while (pos <= (int)right.length()) {
    int bar = right.indexOf('|', pos);
    String part = right.substring(pos, bar < 0 ? right.length() : bar);
    part.trim();
    pos = bar < 0 ? right.length() + 1 : bar + 1;
    if (part.isEmpty()) continue;
    if (r.nAct >= MAX_ACTIONS) { Serial.printf("rule: at most %d actions per rule\n", MAX_ACTIONS); return; }
    const int sp = part.indexOf(' ');
    String err;
    if (!makeAction(sp < 0 ? part : part.substring(0, sp), sp < 0 ? String() : part.substring(sp + 1), r.act[r.nAct], err)) { Serial.printf("rule: %s\n", err.c_str()); return; }
    r.nAct++;
  }
  if (r.nAct == 0) { Serial.println("rule: no action after 'do'"); return; }

  String msg;
  const bool ok = commit(r, msg);
  Serial.println(msg);
  (void)ok;
}
}  // namespace

namespace Rules {
int count() { return nRules; }

bool createFromJson(JsonVariantConst a, String& msg) {
  Rule r = {};
  r.enabled = true;
  r.armed = true;
  r.coolS = 60;
  const String name = a["name"] | "";
  if (!name.isEmpty()) {
    if (!validName(name)) { msg = "name must be 1-23 characters of letters, digits, _ or -"; return false; }
    strlcpy(r.name, name.c_str(), NAME_LEN);
  }
  if (!parseSrc(a["source"] | "", r.src)) { msg = "unknown source, use: temperature humidity pressure gas mic rssi heap button event"; return false; }
  if (!parseOp(a["op"] | "", r.op)) { msg = "unknown operator, use > < >= <= == !="; return false; }
  JsonVariantConst v = a["value"];
  if (v.is<const char*>()) {
    String w = v.as<String>();
    w.toLowerCase();
    if (w == "pressed") r.value = 1; else if (w == "released") r.value = 0;
    else if (!parseNumber(w, r.value)) { msg = "value must be a number"; return false; }
  } else if (v.is<bool>()) {
    r.value = v.as<bool>() ? 1 : 0;
  } else if (v.is<float>()) {
    r.value = v.as<float>();
    if (!isfinite(r.value)) { msg = "value must be a number"; return false; }
  } else { msg = "value is missing"; return false; }
  r.hyst = max(fabsf(r.value) * 0.02f, 0.1f);
  const long forS = a["for_seconds"] | 0L, coolS = a["cooldown_seconds"] | 60L;
  if (forS < 0 || forS > 86400 || coolS < 0 || coolS > 86400) { msg = "for_seconds and cooldown_seconds must be 0 to 86400"; return false; }
  r.forS = forS;
  r.coolS = coolS;
  const String from = a["between_from"] | "", to = a["between_to"] | "";
  if (!from.isEmpty() || !to.isEmpty()) {
    if (!parseClock(from, r.winFrom) || !parseClock(to, r.winTo)) { msg = "between_from and between_to must both be HH:MM"; return false; }
    r.hasWindow = true;
  }
  for (JsonVariantConst act : a["actions"].as<JsonArrayConst>()) {
    if (r.nAct >= MAX_ACTIONS) { msg = String("at most ") + MAX_ACTIONS + " actions per rule"; return false; }
    String err;
    if (!makeAction(act["type"] | "", act["text"] | "", r.act[r.nAct], err)) { msg = err; return false; }
    r.nAct++;
  }
  if (r.nAct == 0) { msg = "a rule needs at least one action"; return false; }
  return commit(r, msg);
}

bool removeRule(const String& which, String& msg) {
  xSemaphoreTake(lock, portMAX_DELAY);
  const int i = findRule(which);
  if (i < 0) { xSemaphoreGive(lock); msg = "no such rule"; return false; }
  const String name = rules[i].name;
  for (int k = i; k < nRules - 1; k++) rules[k] = rules[k + 1];
  nRules--;
  save();
  xSemaphoreGive(lock);
  Store::event("rule %s: deleted", name.c_str());
  msg = "rule " + name + " deleted";
  if (!persisted()) msg += ". WARNING: the SD card still has the old list, so it will come back at reboot";
  return true;
}

bool setEnabled(const String& which, bool on, String& msg) {
  xSemaphoreTake(lock, portMAX_DELAY);
  const int i = findRule(which);
  if (i < 0) { xSemaphoreGive(lock); msg = "no such rule"; return false; }
  rules[i].enabled = on;
  rules[i].condTrue = false;
  rules[i].armed = true;
  const String name = rules[i].name;
  save();
  xSemaphoreGive(lock);
  Store::event("rule %s: %s", name.c_str(), on ? "on" : "off");
  msg = "rule " + name + (on ? " enabled" : " disabled");
  if (!persisted()) msg += ". WARNING: the change could NOT be saved to the SD card, so it will revert at reboot";
  return true;
}

void listJson(JsonArray out) {
  xSemaphoreTake(lock, portMAX_DELAY);
  for (int i = 0; i < nRules; i++) {
    const Rule& r = rules[i];
    JsonObject o = out.add<JsonObject>();
    o["name"] = r.name;
    o["enabled"] = r.enabled;
    o["when"] = describe(r);
    float v;
    if (readSrc(r.src, v)) o["now"] = valueText(v, r.src);
    o["triggered"] = r.condTrue;
    o["fired"] = r.fires;
    if (r.lastFire) o["last_fired_s_ago"] = (millis() - r.lastFire) / 1000;
    JsonArray a = o["actions"].to<JsonArray>();
    for (int k = 0; k < r.nAct; k++) a.add(String(KINDS[r.act[k].kind]) + (r.act[k].arg[0] ? " " : "") + r.act[k].arg);
  }
  xSemaphoreGive(lock);
}

String summary() {
  String t;
  xSemaphoreTake(lock, portMAX_DELAY);
  for (int i = 0; i < nRules; i++) {
    const Rule& r = rules[i];
    t += String(i ? "; " : "") + r.name + (r.enabled ? "" : " (off)") + ": when " + describe(r);
  }
  xSemaphoreGive(lock);
  return t.isEmpty() ? String("no rules") : t;
}

void snapshot(JsonArray out) {
  xSemaphoreTake(lock, portMAX_DELAY);
  for (int i = 0; i < nRules; i++) out.add(String(rules[i].name) + (rules[i].enabled ? "" : " (off)") + ": " + describe(rules[i]));
  xSemaphoreGive(lock);
}

void begin() {
  lock = xSemaphoreCreateMutex();
  load();
  xTaskCreatePinnedToCore(ruleTask, "rules", 8192, nullptr, 1, nullptr, 0);
}

void command(const String& argsIn) {
  String args = argsIn;
  args.trim();
  const int sp = args.indexOf(' ');
  const String sub = sp < 0 ? args : args.substring(0, sp);
  String rest = sp < 0 ? String() : args.substring(sp + 1);
  rest.trim();

  if (sub.isEmpty() || sub == "list") {
    listRules();
  } else if (sub == "sources") {
    for (int i = 0; i < SrcCount; i++) {
      float v;
      Serial.printf("%-12s %-5s now %s\n", SRC[i].name, SRC[i].unit, readSrc((Src)i, v) ? valueText(v, (Src)i).c_str() : "no reading");
    }
  } else if (sub == "add") {
    addRule(rest);
  } else if (sub == "clear") {
    xSemaphoreTake(lock, portMAX_DELAY);
    nRules = 0;
    save();
    xSemaphoreGive(lock);
    Serial.println("rules: all removed");
    Store::event("rules: all removed");
  } else if (sub == "on" || sub == "off" || sub == "del" || sub == "test") {
    xSemaphoreTake(lock, portMAX_DELAY);
    const int i = findRule(rest);
    if (i < 0) {
      xSemaphoreGive(lock);
      Serial.println("rule: no such rule, see: rule list");
      return;
    }
    Rule copy = rules[i];
    if (sub == "del") {
      for (int k = i; k < nRules - 1; k++) rules[k] = rules[k + 1];
      nRules--;
      save();
    } else if (sub != "test") {
      rules[i].enabled = (sub == "on");
      rules[i].condTrue = false;
      rules[i].armed = true;
      save();
    }
    xSemaphoreGive(lock);
    if (sub == "test") fire(copy, "manual test");
    else Serial.printf("rule %s: %s\n", copy.name, sub == "del" ? "deleted" : sub == "on" ? "enabled" : "disabled");
    if (sub != "test") Store::event("rule %s: %s", copy.name, sub.c_str());
  } else {
    usage();
  }
}
}  // namespace Rules
