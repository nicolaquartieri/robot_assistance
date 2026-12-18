#include "web.h"
#include "config.h"

#ifndef NO_WEB
#include <ArduinoJson.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include "audio_out.h"
#include "brain.h"
#include "camera.h"
#include "settings.h"
#include "storage.h"
#include "emotion.h"
#include "env.h"
#include "rules.h"
#include "eyes_controller.h"
#include "wakeword.h"

extern void robotWake();  // main.cpp: resets the sleepy timer

namespace {
constexpr const char* WEB_DIR = "/tars/web";

// One of these per server: the task serves requests until `stop`, then flags `done` and ends itself.
struct Serv {
  WebServer* srv = nullptr;
  volatile bool stop = false;
  volatile bool done = false;
};
Serv ctlServ, strServ;
WebServer*& ctl = ctlServ.srv;
volatile bool streamViewer = false;    // a client is receiving frames right now
volatile bool streamEnded = false;     // the stream handler returned: tick() shuts the stream server down
volatile bool streamStopRequested = false;
uint32_t streamStartedMs = 0;
uint32_t streamFrames = 0;
bool wanted = false;              // someone wants the server up (start requested, not stopped since)
volatile bool stopRequested = false;
bool enabledSetting = WEB_ENABLED;
uint32_t lastTry = 0;

const char FALLBACK[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>TARS</title><style>body{font:16px system-ui;background:#111;color:#ddd;max-width:34em;margin:2em auto;padding:0 1em}code{background:#222;padding:.1em .3em}
pre{background:#222;padding:1em;overflow:auto}a{color:#8cf}</style></head><body><h1>TARS</h1>
<p>The web server is running, but the page files are not on the SD card.</p>
<p>Copy the <code>web</code> folder of the project (index.html, app.js, style.css) to the card as <code>/tars/web/</code> and reload.</p>
<p>The API works without them: <a href="/api/status">/api/status</a></p><pre id="s">loading...</pre>
<script>fetch('/api/status').then(r=>r.json()).then(j=>{document.getElementById('s').textContent=JSON.stringify(j,null,2)})</script></body></html>)HTML";

// Every handler asks this first. No password yet: the single place to add one later.
bool authorized() { return true; }

// POST/PUT/DELETE must carry a custom header. A page on another site cannot send one without a CORS preflight, and we serve no
// CORS headers, so a random website cannot drive the robot through the browser of someone on the home network.
bool allowed(bool write) {
  if (!authorized()) { ctl->send(401, "application/json", "{\"error\":\"unauthorized\"}"); return false; }
  if (write && ctl->header("X-TARS") != "1") {
    ctl->send(403, "application/json", "{\"error\":\"missing X-TARS header\"}");
    return false;
  }
  return true;
}

void sendJson(JsonDocument& d, int code = 200) {
  String out;
  serializeJson(d, out);
  ctl->sendHeader("Cache-Control", "no-store");
  ctl->send(code, "application/json", out);
}

void sendError(int code, const char* msg) {
  JsonDocument d;
  d["error"] = msg;
  sendJson(d, code);
}

const char* mimeFor(const String& path) {
  if (path.endsWith(".html")) return "text/html";
  if (path.endsWith(".js")) return "text/javascript";
  if (path.endsWith(".css")) return "text/css";
  if (path.endsWith(".json")) return "application/json";
  if (path.endsWith(".svg")) return "image/svg+xml";
  if (path.endsWith(".png")) return "image/png";
  if (path.endsWith(".ico")) return "image/x-icon";
  return "application/octet-stream";
}

// Static files from /tars/web/ on the card; only plain names, no "..".
void handleFile() {
  if (!allowed(false)) return;
  String path = ctl->uri();
  if (path == "/") path = "/index.html";
  if (path.indexOf("..") >= 0 || path.indexOf("//") >= 0) { sendError(400, "bad path"); return; }
  for (size_t i = 0; i < path.length(); i++) {
    const char c = path[i];
    if (!(isalnum(c) || c == '/' || c == '.' || c == '_' || c == '-')) { sendError(400, "bad path"); return; }
  }
  size_t len = 0;
  char* data = Store::ready() ? Store::read((String(WEB_DIR) + path).c_str(), len) : nullptr;
  if (data) {
    ctl->sendHeader("Cache-Control", "no-cache");
    ctl->send_P(200, mimeFor(path), data, len);  // on the ESP32 send_P is a plain copy, fine for RAM
    free(data);
  } else if (path == "/index.html") {
    ctl->send_P(200, "text/html", FALLBACK);
  } else {
    sendError(404, "not found");
  }
}

void handleStatus() {
  if (!allowed(false)) return;
  static const char* const SN[] = {"idle", "thinking", "speaking"};
  JsonDocument d;
  d["uptime_s"] = millis() / 1000;
  d["reset_reason"] = Store::resetReason();
  d["ip"] = WiFi.localIP().toString();
  d["rssi"] = WiFi.RSSI();
  d["chip_temp_c"] = roundf(temperatureRead() * 10) / 10;  // the ESP32-S3 internal sensor: die temperature, a few degrees above the air
  d["heap_internal_kb"] = ESP.getFreeHeap() / 1024;
  d["heap_largest_kb"] = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024;
  d["psram_free_kb"] = ESP.getFreePsram() / 1024;
  d["state"] = SN[(int)Brain::state()];
  String model, voice;
  uint32_t rate;
  Brain::getTts(model, rate, voice);
  {
    String lurl;
    Brain::getLocalServer(lurl);
    d["llm"] = Brain::local() ? "TARS server (" + lurl + ")" : String(LLM_MODEL) + " (OpenRouter)";
  }
  d["tts"]["model"] = model;
  d["tts"]["voice"] = voice;
  d["volume"] = Audio::volume();
  d["history_turns"] = Brain::historyTurns();
  d["memory_facts"] = Brain::memoryCount();  // -1 = not known yet
  d["sd"] = Store::statusLine();
  {
    Env::Reading e;
    d["env"]["sensor"] = Env::ready();
    if (Env::get(e)) {
      d["env"]["temperature_c"] = roundf(e.temperatureC * 10) / 10;
      d["env"]["humidity_percent"] = roundf(e.humidityPct * 10) / 10;
      d["env"]["pressure_hpa"] = roundf(e.pressureHpa * 10) / 10;
      d["env"]["gas_resistance_kohm"] = roundf(e.gasKohm * 10) / 10;
    }
  }
  Rules::listJson(d["rules"].to<JsonArray>());
  d["stream"]["active"] = streamViewer;
  d["stream"]["port"] = WEB_STREAM_PORT;
  d["wake"]["enabled"] = Wake::enabled();
  d["wake"]["best"] = Wake::bestAvg();
  d["wake"]["detections"] = Wake::detectionCount();
  d["camera"]["resolution"] = Camera::resolution();
  d["camera"]["quality"] = Camera::quality();
  d["camera"]["vflip"] = Camera::vflip();
  d["camera"]["hmirror"] = Camera::hmirror();
  sendJson(d);
}

void handleRules() {
  if (!allowed(false)) return;
  JsonDocument d;
  Rules::listJson(d["rules"].to<JsonArray>());
  sendJson(d);
}

void handleWebStop() {
  if (!allowed(true)) return;
  JsonDocument d;
  d["ok"] = true;
  d["note"] = "web server stopping; restart with `web on` on the console or /web on in Telegram";
  sendJson(d);
  Web::stop();  // the actual teardown happens from loop(), after this response is on the wire
}


// ---- request helpers ----
bool readBody(JsonDocument& d) {
  const String& body = ctl->arg("plain");
  if (body.isEmpty()) return true;  // nothing to change is fine for most calls
  if (deserializeJson(d, body)) { sendError(400, "bad JSON"); return false; }
  return true;
}

void sendOk() {
  JsonDocument d;
  d["ok"] = true;
  sendJson(d);
}

bool safeName(const String& n, const char* ext) {
  if (n.isEmpty() || n.length() > 40 || !n.endsWith(ext)) return false;
  for (size_t i = 0; i < n.length(); i++) {
    const char c = n[i];
    if (!(isalnum(c) || c == '_' || c == '-' || c == '.')) return false;
  }
  return n.indexOf("..") < 0;
}

// A camera frame copied to PSRAM so the camera lock is not held while the network is slow.
uint8_t* grabCopy(size_t& len) {
  const uint8_t* jpg;
  if (!Camera::capture(jpg, len)) return nullptr;
  uint8_t* copy = (uint8_t*)ps_malloc(len);
  if (copy) memcpy(copy, jpg, len);
  Camera::release();
  return copy;
}

// ---- settings ----
void fillSettings(JsonDocument& d) {
  d["volume"] = Audio::volume();
  const Audio::FxSettings f = Audio::fxGet();
  d["fx"]["on"] = f.on;
  d["fx"]["pitch"] = f.pitch;
  d["fx"]["hp"] = f.hp;
  d["fx"]["lp"] = f.lp;
  d["fx"]["ring"] = f.ring;
  d["fx"]["ringhz"] = f.ringHz;
  d["fx"]["drive"] = f.drive;
  d["wake"]["enabled"] = Wake::enabled();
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
  {
    String lurl;
    Brain::getLocalServer(lurl);
    d["brain"]["backend"] = Brain::local() ? "local" : "cloud";
    d["brain"]["local_url"] = lurl;
    d["brain"]["cloud_model"] = LLM_MODEL;
  }
  d["tz_offset_min"] = Store::tzOffsetMin();
  d["log"]["conversations"] = Store::conversationLog();
  d["log"]["max_kb"] = Store::logMaxKb();
  d["camera"]["resolution"] = Camera::resolution();
  d["camera"]["resolutions"] = Camera::resolutionNames();
  d["camera"]["quality"] = Camera::quality();
  d["camera"]["vflip"] = Camera::vflip();
  d["camera"]["hmirror"] = Camera::hmirror();
  d["web"]["enabled"] = Web::enabled();
}

void handleSettingsGet() {
  if (!allowed(false)) return;
  JsonDocument d;
  fillSettings(d);
  sendJson(d);
}

// Partial update: only the keys present are applied, each through the same setter the console uses.
void handleSettingsPost() {
  if (!allowed(true)) return;
  JsonDocument in;
  if (!readBody(in)) return;
  if (!in["volume"].isNull()) Audio::setVolume(in["volume"]);
  if (in["fx"].is<JsonObject>()) {
    Audio::FxSettings f = Audio::fxGet();
    f.on = in["fx"]["on"] | f.on;
    f.pitch = in["fx"]["pitch"] | f.pitch;
    f.hp = in["fx"]["hp"] | f.hp;
    f.lp = in["fx"]["lp"] | f.lp;
    f.ring = in["fx"]["ring"] | f.ring;
    f.ringHz = in["fx"]["ringhz"] | f.ringHz;
    f.drive = in["fx"]["drive"] | f.drive;
    Audio::fxSet(f);
  }
  if (in["wake"].is<JsonObject>()) {
    if (!in["wake"]["enabled"].isNull()) Wake::setEnabled(in["wake"]["enabled"]);
    if (!in["wake"]["cutoff"].isNull()) Wake::setCutoff(in["wake"]["cutoff"]);
    if (!in["wake"]["window"].isNull()) Wake::setWindow(in["wake"]["window"]);
    if (!in["wake"]["gain"].isNull()) Wake::setGain(in["wake"]["gain"]);
  }
  if (in["tts"].is<JsonObject>()) {
    String model, voice;
    uint32_t rate;
    Brain::getTts(model, rate, voice);
    const String m = String(in["tts"]["model"] | model.c_str());
    if (!m.isEmpty()) Brain::setTts(m, in["tts"]["rate"] | rate, String(in["tts"]["voice"] | voice.c_str()));
  }
  if (!in["history_turns"].isNull()) Brain::setHistoryTurns(in["history_turns"]);
  if (in["brain"].is<JsonObject>()) {
    if (!in["brain"]["local_url"].isNull() && !Brain::setLocalServer(String(in["brain"]["local_url"].as<const char*>()))) {
      sendError(400, "the server address must look like http://192.168.1.29:8000");
      return;
    }
    if (!in["brain"]["backend"].isNull()) {
      const String b = in["brain"]["backend"].as<String>();
      if (b != "local" && b != "cloud") { sendError(400, "backend must be local or cloud"); return; }
      Brain::setLocal(b == "local");
    }
  }
  if (!in["tz_offset_min"].isNull()) Store::setTzOffsetMin(in["tz_offset_min"]);
  if (in["log"].is<JsonObject>()) {
    if (!in["log"]["conversations"].isNull()) Store::setConversationLog(in["log"]["conversations"]);
    if (!in["log"]["max_kb"].isNull()) Store::setLogMaxKb(in["log"]["max_kb"]);
  }
  if (in["camera"].is<JsonObject>()) {
    if (!in["camera"]["resolution"].isNull() && !Camera::setResolution(String(in["camera"]["resolution"].as<const char*>()))) {
      sendError(400, "unknown resolution");
      return;
    }
    if (!in["camera"]["quality"].isNull()) Camera::setQuality(in["camera"]["quality"]);
    if (!in["camera"]["vflip"].isNull() || !in["camera"]["hmirror"].isNull())
      Camera::setOrientation(in["camera"]["vflip"] | Camera::vflip(), in["camera"]["hmirror"] | Camera::hmirror());
  }
  if (in["web"]["enabled"].is<bool>()) Web::setEnabled(in["web"]["enabled"]);
  JsonDocument out;
  fillSettings(out);
  sendJson(out);
}

// Checks that the Mac answers and has the model; the page shows the message.
void handleBrainTest() {
  if (!allowed(true)) return;
  String msg;
  const bool ok = Brain::probeLocal(msg);
  JsonDocument d;
  d["ok"] = ok;
  d["message"] = msg;
  sendJson(d);
}

void handleSave() {
  if (!allowed(true)) return;
  if (!Store::ready()) { sendError(503, "no SD card"); return; }
  if (!Settings::save()) { sendError(500, "the settings file on the SD card does not match what was saved"); return; }
  sendOk();
}

// ---- face, sounds, talking ----
void handleEmotions() {
  if (!allowed(false)) return;
  JsonDocument d;
  JsonArray a = d["emotions"].to<JsonArray>();
  for (uint8_t i = 0; i < static_cast<uint8_t>(Emotion::Count); i++) a.add(Eyes::name(static_cast<Emotion>(i)));
  JsonArray c = d["chimes"].to<JsonArray>();
  for (uint8_t i = 0; i < static_cast<uint8_t>(Chord::Count); i++) c.add(Audio::name(static_cast<Chord>(i)));
  sendJson(d);
}

void handleEmotion() {
  if (!allowed(true)) return;
  JsonDocument in;
  if (!readBody(in)) return;
  Emotion e;
  if (!Eyes::parse(String(in["name"] | ""), e)) { sendError(400, "unknown emotion"); return; }
  robotWake();
  Eyes::set(e);
  sendOk();
}

void handleChime() {
  if (!allowed(true)) return;
  JsonDocument in;
  if (!readBody(in)) return;
  Chord c;
  if (!Audio::parse(String(in["name"] | ""), c)) { sendError(400, "unknown chime"); return; }
  Audio::play(c);
  sendOk();
}

void handleSay() {
  if (!allowed(true)) return;
  JsonDocument in;
  if (!readBody(in)) return;
  const String text = String(in["text"] | "");
  if (text.isEmpty() || text.length() > 600) { sendError(400, "text must be 1-600 characters"); return; }
  if (Brain::busy()) { sendError(409, "TARS is busy"); return; }
  robotWake();
  Brain::say(text);
  sendOk();
}

// Silent replies are shown on the page (via /api/last), nothing is spoken. The picture TARS took, if any, is kept for the page.
uint8_t* lastPhoto = nullptr;
size_t lastPhotoLen = 0;
uint32_t lastPhotoSeq = 0;

void webReply(const String&, Emotion, bool, const uint8_t* jpeg, size_t jpegLen) {
  uint8_t* copy = jpeg ? (uint8_t*)ps_malloc(jpegLen) : nullptr;
  if (copy) memcpy(copy, jpeg, jpegLen);
  uint8_t* old = lastPhoto;
  lastPhoto = copy;
  lastPhotoLen = copy ? jpegLen : 0;
  lastPhotoSeq = Brain::lastExchange().seq;  // the exchange is recorded just before this callback runs
  free(old);
}

void handleAsk() {
  if (!allowed(true)) return;
  JsonDocument in;
  if (!readBody(in)) return;
  const String text = String(in["text"] | "");
  if (text.isEmpty() || text.length() > 600) { sendError(400, "text must be 1-600 characters"); return; }
  robotWake();
  const bool silent = in["silent"] | false;
  const bool ok = silent ? Brain::askTextRemote(text, webReply) : (!Brain::busy() && (Brain::askText(text), true));
  if (!ok) { sendError(409, "TARS is busy or offline"); return; }
  sendOk();
}

void handleLast() {
  if (!allowed(false)) return;
  static const char* const SN[] = {"idle", "thinking", "speaking"};
  const Brain::Exchange x = Brain::lastExchange();
  JsonDocument d;
  d["seq"] = x.seq;
  d["heard"] = x.heard;
  d["text"] = x.text;
  d["emotion"] = Eyes::name(x.emotion);
  d["ok"] = x.ok;
  d["state"] = SN[(int)Brain::state()];
  d["busy"] = Brain::busy();
  d["photo"] = lastPhoto && lastPhotoSeq == x.seq;
  sendJson(d);
}

void handleLastPhoto() {
  if (!allowed(false)) return;
  if (!lastPhoto) { sendError(404, "no picture"); return; }
  ctl->sendHeader("Cache-Control", "no-store");
  ctl->send_P(200, "image/jpeg", (const char*)lastPhoto, lastPhotoLen);
}

// ---- persona and memory ----
void handlePersonaGet() {
  if (!allowed(false)) return;
  JsonDocument d;
  d["text"] = Settings::persona();
  d["card"] = Store::ready();
  sendJson(d);
}

void handlePersonaPut() {
  if (!allowed(true)) return;
  if (!Store::ready()) { sendError(503, "no SD card"); return; }
  JsonDocument in;
  if (!readBody(in)) return;
  const String text = String(in["text"] | "");
  if (text.length() < 40 || text.length() > 12000) { sendError(400, "persona must be 40-12000 characters"); return; }
  if (!Store::replaceVerified("/tars/persona.txt", text.c_str(), text.length())) { sendError(500, "the persona on the SD card does not match what was sent"); return; }
  if (!Settings::reloadPersona()) { sendError(500, "could not load the saved persona"); return; }
  sendOk();
}

void handlePersonaReset() {
  if (!allowed(true)) return;
  if (!Settings::resetPersona()) { sendError(503, "no SD card"); return; }
  sendOk();
}

void handleMemoryGet() {
  if (!allowed(false)) return;
  String joined;
  int n;
  if (!Brain::memoryList(joined, n)) { sendError(502, "cannot reach the TARS server on the Mac"); return; }
  JsonDocument d;
  JsonArray a = d["facts"].to<JsonArray>();
  for (int from = 0, i = 0; i < n; i++) {
    int nl = joined.indexOf('\n', from);
    if (nl < 0) nl = joined.length();
    a.add(joined.substring(from, nl));
    from = nl + 1;
  }
  sendJson(d);
}

void handleForget() {
  if (!allowed(true)) return;
  JsonDocument in;
  if (!readBody(in)) return;
  const String which = in["n"].is<const char*>() ? String(in["n"].as<const char*>()) : String(in["n"] | 0);
  const int r = Brain::memoryForget(which);
  if (r == 0) { sendError(400, "no such number"); return; }
  if (r < 0) { sendError(502, "cannot reach the TARS server on the Mac"); return; }
  sendOk();
}

void handleHistoryClear() {
  if (!allowed(true)) return;
  Brain::clearHistory();
  sendOk();
}

void handleLog() {
  if (!allowed(false)) return;
  const int bytes = constrain(ctl->arg("bytes").toInt() ? ctl->arg("bytes").toInt() : 4000, 200, 16000);
  ctl->sendHeader("Cache-Control", "no-store");
  ctl->send(200, "text/plain; charset=utf-8", Store::tailString(bytes));
}

// ---- camera ----
void handleSnapshot() {
  if (!allowed(false)) return;
  size_t len;
  uint8_t* jpg = grabCopy(len);
  if (!jpg) { sendError(503, "camera not available"); return; }
  ctl->sendHeader("Cache-Control", "no-store");
  ctl->send_P(200, "image/jpeg", (const char*)jpg, len);
  free(jpg);
}

void handleSnapshotSave() {
  if (!allowed(true)) return;
  if (!Store::ready()) { sendError(503, "no SD card"); return; }
  size_t len;
  uint8_t* jpg = grabCopy(len);
  if (!jpg) { sendError(503, "camera not available"); return; }
  char stamp[24];
  Store::timestampName(stamp, sizeof(stamp));
  const String name = String(stamp) + "_" + Camera::resolution() + ".jpg";
  const bool onCard = Store::replaceVerified((String("/tars/photos/") + name).c_str(), (const char*)jpg, len);
  free(jpg);
  if (!onCard) { sendError(500, "the photo could not be written to the SD card"); return; }
  Store::event("web: photo saved %s (%u KB)", name.c_str(), (unsigned)(len / 1024));
  JsonDocument d;
  d["ok"] = true;
  d["name"] = name;
  d["bytes"] = len;
  sendJson(d);
}

void listPhoto(const char* name, size_t size, void* ctx) {
  JsonObject o = static_cast<JsonArray*>(ctx)->add<JsonObject>();
  o["name"] = name;
  o["bytes"] = size;
}

void handlePhotos() {
  if (!allowed(false)) return;
  JsonDocument d;
  JsonArray a = d["photos"].to<JsonArray>();
  Store::list("/tars/photos", listPhoto, &a);
  sendJson(d);
}

void handlePhoto() {
  if (!allowed(ctl->method() != HTTP_GET)) return;
  const String name = ctl->arg("name");
  if (!safeName(name, ".jpg")) { sendError(400, "bad name"); return; }
  const String path = String("/tars/photos/") + name;
  if (ctl->method() == HTTP_DELETE) {
    Store::remove(path.c_str());
    sendOk();
    return;
  }
  size_t len;
  char* data = Store::read(path.c_str(), len);
  if (!data) { sendError(404, "not found"); return; }
  ctl->sendHeader("Content-Disposition", String("inline; filename=\"") + name + "\"");
  ctl->send_P(200, "image/jpeg", data, len);
  free(data);
}

void serveLoop(void* arg) {
  Serv* sv = static_cast<Serv*>(arg);
  while (!sv->stop) {
    sv->srv->handleClient();
    delay(2);
  }
  sv->done = true;
  vTaskDelete(nullptr);
}

void haltServer(Serv& sv) {
  if (!sv.srv) return;
  sv.stop = true;
  for (int i = 0; i < 150 && !sv.done; i++) delay(20);  // the task leaves its loop within a few ms (a stream within one frame)
  if (!sv.done) {  // stuck in a handler: leaking the server is safer than deleting it under a running task
    Store::event("web: a server task did not stop in time");
    return;
  }
  sv.srv->stop();
  delete sv.srv;
  sv.srv = nullptr;
}

// ---- live video: MJPEG on its own server, because a stream handler blocks its task for as long as the viewer watches ----
void handleStream() {
  if (streamViewer) { strServ.srv->send(503, "text/plain", "one viewer at a time"); return; }
  streamViewer = true;
  WiFiClient client = strServ.srv->client();
  client.setNoDelay(true);
  client.print("HTTP/1.1 200 OK\r\nContent-Type: multipart/x-mixed-replace; boundary=tarsframe\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
  uint8_t* buf = nullptr;
  size_t cap = 0;
  const uint32_t t0 = millis();
  uint32_t frames = 0, lastFrame = 0;
  Store::event("web: stream started");
  while (client.connected() && !strServ.stop && millis() - t0 < WEB_STREAM_MAX_S * 1000UL) {
    const uint32_t gap = Brain::busy() ? WEB_STREAM_BUSY_FRAME_MS : WEB_STREAM_FRAME_MS;
    if (millis() - lastFrame < gap) { delay(5); continue; }
    const uint8_t* jpg;
    size_t len;
    if (!Camera::grabStream(jpg, len)) break;
    if (len > cap) { free(buf); buf = (uint8_t*)ps_malloc(cap = len + 8192); }
    if (buf) memcpy(buf, jpg, len);
    Camera::release();  // never hold the camera while the network is slow: a "look" from the brain can slip in between frames
    if (!buf) break;
    lastFrame = millis();
    char hdr[96];
    const int n = snprintf(hdr, sizeof(hdr), "--tarsframe\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n", (unsigned)len);
    bool ok = client.write((const uint8_t*)hdr, n) == (size_t)n;
    for (size_t off = 0; ok && off < len;) {  // chunked so one slow client cannot hold the task for long
      const size_t w = client.write(buf + off, min((size_t)4096, len - off));
      if (!w) ok = false;
      off += w;
    }
    ok = ok && client.write((const uint8_t*)"\r\n", 2) == 2;
    if (!ok) break;
    frames++;
  }
  free(buf);
  streamFrames = frames;
  Store::event("web: stream ended after %lu s, %lu frames", (unsigned long)((millis() - t0) / 1000), (unsigned long)frames);
  streamViewer = false;
  streamEnded = true;
}

bool startStream() {
  if (strServ.srv) return true;
  if (heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) < 20 * 1024) {
    Store::event("web: stream refused, internal heap too low");
    return false;
  }
  strServ.srv = new WebServer(WEB_STREAM_PORT);
  strServ.srv->on("/stream", HTTP_GET, handleStream);
  strServ.srv->begin();
  strServ.stop = strServ.done = false;
  streamEnded = streamStopRequested = false;
  streamStartedMs = millis();
  xTaskCreatePinnedToCore(serveLoop, "web-stream", WEB_STREAM_TASK_STACK, &strServ, WEB_TASK_PRIORITY, nullptr, 0);
  return true;
}

void handleStreamStart() {
  if (!allowed(true)) return;
  if (!startStream()) { sendError(503, "not enough free memory for the video stream"); return; }
  JsonDocument d;
  d["ok"] = true;
  d["port"] = WEB_STREAM_PORT;
  d["max_s"] = WEB_STREAM_MAX_S;
  sendJson(d);
}

void handleStreamStop() {
  if (!allowed(true)) return;
  streamStopRequested = true;
  sendOk();
}

void doStart() {
  if (ctl || WiFi.status() != WL_CONNECTED) return;
  const uint32_t heap0 = ESP.getFreeHeap();
  ctl = new WebServer(WEB_PORT);
  static const char* HEADERS[] = {"X-TARS"};
  ctl->collectHeaders(HEADERS, 1);
  ctl->on("/api/status", HTTP_GET, handleStatus);
  ctl->on("/api/rules", HTTP_GET, handleRules);
  ctl->on("/api/web/stop", HTTP_POST, handleWebStop);
  ctl->on("/api/stream/start", HTTP_POST, handleStreamStart);
  ctl->on("/api/stream/stop", HTTP_POST, handleStreamStop);
  ctl->on("/api/settings", HTTP_GET, handleSettingsGet);
  ctl->on("/api/settings", HTTP_POST, handleSettingsPost);
  ctl->on("/api/save", HTTP_POST, handleSave);
  ctl->on("/api/emotions", HTTP_GET, handleEmotions);
  ctl->on("/api/emotion", HTTP_POST, handleEmotion);
  ctl->on("/api/chime", HTTP_POST, handleChime);
  ctl->on("/api/say", HTTP_POST, handleSay);
  ctl->on("/api/ask", HTTP_POST, handleAsk);
  ctl->on("/api/last", HTTP_GET, handleLast);
  ctl->on("/api/last/photo", HTTP_GET, handleLastPhoto);
  ctl->on("/api/persona", HTTP_GET, handlePersonaGet);
  ctl->on("/api/persona", HTTP_PUT, handlePersonaPut);
  ctl->on("/api/persona/reset", HTTP_POST, handlePersonaReset);
  ctl->on("/api/memory", HTTP_GET, handleMemoryGet);
  ctl->on("/api/memory/forget", HTTP_POST, handleForget);
  ctl->on("/api/history/clear", HTTP_POST, handleHistoryClear);
  ctl->on("/api/brain/test", HTTP_POST, handleBrainTest);
  ctl->on("/api/log", HTTP_GET, handleLog);
  ctl->on("/api/snapshot", HTTP_GET, handleSnapshot);
  ctl->on("/api/snapshot/save", HTTP_POST, handleSnapshotSave);
  ctl->on("/api/photos", HTTP_GET, handlePhotos);
  ctl->on("/api/photo", HTTP_ANY, handlePhoto);
  ctl->onNotFound(handleFile);
  ctl->begin();
  ctlServ.stop = ctlServ.done = false;
  xTaskCreatePinnedToCore(serveLoop, "web", WEB_TASK_STACK, &ctlServ, WEB_TASK_PRIORITY, nullptr, 0);
  const uint32_t heap1 = ESP.getFreeHeap();
  Serial.printf("web: %s (internal heap %u KB -> %u KB, largest block %u KB)\n", Web::url().c_str(), (unsigned)(heap0 / 1024),
                (unsigned)(heap1 / 1024), (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
  Store::event("web: started at %s, internal heap %u -> %u KB", Web::url().c_str(), (unsigned)(heap0 / 1024), (unsigned)(heap1 / 1024));
}

void doStop() {
  if (!ctl) return;
  const uint32_t heap0 = ESP.getFreeHeap();
  haltServer(strServ);
  streamViewer = false;
  haltServer(ctlServ);
  Serial.printf("web: stopped (internal heap %u KB -> %u KB)\n", (unsigned)(heap0 / 1024), (unsigned)(ESP.getFreeHeap() / 1024));
  Store::event("web: stopped, internal heap %u -> %u KB", (unsigned)(heap0 / 1024), (unsigned)(ESP.getFreeHeap() / 1024));
}
}  // namespace

namespace Web {
void begin(bool skip) {
  if (skip) {
    Serial.println("web: skipped (button held at power-on); `web on` starts it");
    Store::event("web: skipped at boot (button held)");
    return;
  }
  if (!enabledSetting) {
    Serial.println("web: disabled in config.json; `web on` starts it");
    return;
  }
  wanted = true;
}

void tick() {
  if (stopRequested) {
    stopRequested = false;
    wanted = false;
    doStop();
  }
  // The stream server only lives while someone watches: the viewer left, it was told to stop, or nobody ever connected.
  if (strServ.srv && (streamEnded || streamStopRequested || (!streamViewer && millis() - streamStartedMs > WEB_STREAM_IDLE_S * 1000UL))) {
    const uint32_t heap0 = ESP.getFreeHeap();
    haltServer(strServ);
    streamViewer = streamEnded = streamStopRequested = false;
    Serial.printf("web: stream server stopped (internal heap %u KB -> %u KB)\n", (unsigned)(heap0 / 1024), (unsigned)(ESP.getFreeHeap() / 1024));
  }
  if (wanted && !ctl && millis() - lastTry > 3000 && WiFi.status() == WL_CONNECTED) {  // retries when WiFi was down at boot
    lastTry = millis();
    doStart();
  }
}

void start() { stopRequested = false; wanted = true; lastTry = 0; }
void stop() { stopRequested = true; }
bool running() { return ctl != nullptr; }
String url() { return ctl ? String("http://") + WiFi.localIP().toString() + (WEB_PORT == 80 ? "" : String(":") + WEB_PORT) + "/" : String(); }
String statusLine() {
  if (ctl) return "Web: " + url();
  return wanted ? "Web: starting (waiting for WiFi)" : "Web: off";
}
void setEnabled(bool on) { enabledSetting = on; }
bool enabled() { return enabledSetting; }
}  // namespace Web

#else  // NO_WEB: the module is compiled out
namespace Web {
void begin(bool) {}
void tick() {}
void start() {}
void stop() {}
bool running() { return false; }
String url() { return ""; }
String statusLine() { return "Web: not built"; }
void setEnabled(bool) {}
bool enabled() { return false; }
}  // namespace Web
#endif
