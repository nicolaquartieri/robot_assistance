#include "brain.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include "yielding_client.h"
#include <mbedtls/base64.h>
#include "agent.h"
#include "audio_out.h"
#include "camera.h"
#include "config.h"
#include "eyes_controller.h"
#include "persona.h"
#include "secrets.h"
#include "settings.h"
#include "storage.h"
#include "tls_mem.h"

extern const uint8_t rootca_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t rootca_crt_bundle_end[] asm("_binary_x509_crt_bundle_end");

namespace {
constexpr const char* API = "https://openrouter.ai/api/v1";
constexpr const char* AUDIO_TOKEN = "@@AUDIO@@";  // placeholders spliced with base64 after serializing
constexpr const char* IMAGE_TOKEN = "@@IMAGE@@";
constexpr size_t TTS_BUF_BYTES = 1024 * 1024;     // ~21 s at 24 kHz

YieldingClient client;
YieldingPlainClient plain;  // plain HTTP to the local Ollama server: no TLS, so no handshake and far less internal RAM
HTTPClient http;
bool useLocal = LLM_USE_LOCAL;
String localUrl = LLM_LOCAL_URL;
int memCount = -1;  // facts the server reports remembering; -1 = not known yet
SemaphoreHandle_t cfgLock = nullptr;  // the web/console tasks change the local server while the brain task reads it
volatile bool lastWasLocal = false;   // which brain the last request used, for error messages
TaskHandle_t worker = nullptr;
int16_t* ttsBuf = nullptr;

String ttsModel = TTS_MODEL;
String ttsVoice = TTS_VOICE;  // empty = send no voice (the free Fish model rejects Gemini voice names)
uint32_t ttsRate = TTS_SAMPLE_RATE;

struct Job {
  enum Kind { Text, Audio, Say, Look, Photo } kind;  // Look = camera follow-up, Photo = picture sent by the user
  uint32_t t0;  // when the request was made, to log time-to-voice
  String text;
  const int16_t* pcm;
  size_t samples;
  const uint8_t* img;  // JPEG for Look / Photo
  size_t imgLen;
  Brain::ReplyFn onReply;  // set for remote jobs: nothing is spoken, the reply goes to this callback
};
Job job;
volatile bool warmReq = false;
volatile bool jobBusy = false;

String histUser[HISTORY_MAX_TURNS], histBot[HISTORY_MAX_TURNS];
int histCount = 0;
int histLimit = HISTORY_TURNS;  // turns kept; adjustable through config.json

enum class Err : uint8_t { Ok, Network, Auth, Credits, RateLimit, Server, BadReply, Internal };

Err classify(int code) {
  if (code < 0) return Err::Network;
  if (code == 401 || code == 403) return Err::Auth;
  if (code == 402) return Err::Credits;
  if (code == 429) return Err::RateLimit;
  if (code >= 500) return Err::Server;
  return Err::BadReply;
}
bool transient(Err e) { return e == Err::Network || e == Err::Server || e == Err::RateLimit; }

volatile Brain::State stateNow = Brain::State::Idle;

struct Reply {
  String heard, text;
  bool look = false;  // cloud: the answer needs a picture from the camera
  bool priv = false;  // local: the answer used the calendar, so it is kept out of the history a cloud request would send
  Emotion emotion = Emotion::Neutral;
  const uint8_t* jpg = nullptr;  // local agent: the frame a take_photo tool grabbed; the camera stays locked until the caller releases it
  size_t jpgLen = 0;
};

// Stream that collects an HTTP body (chunked or not) straight into a PSRAM buffer.
class BufSink : public Stream {
 public:
  BufSink(uint8_t* b, size_t c) : buf(b), cap(c) {}
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t* d, size_t n) override {
    size_t take = min(n, cap - len);
    memcpy(buf + len, d, take);
    len += take;
    // Start playing once ~250 ms is buffered; providers that stream audio then speak almost at once.
    if (!started && len >= rate / 4 * 2) {
      started = true;
      Audio::streamBegin((const int16_t*)buf, rate);
      if (t0) Serial.printf("voice starts %lu ms after the request\n", (unsigned long)(millis() - t0));
    }
    if (started) Audio::streamAppend(len / 2);
    return n;  // report success so the caller keeps draining; extra bytes are dropped
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  uint8_t* buf;
  size_t cap, len = 0;
  uint32_t rate = 24000, t0 = 0;
  bool started = false;
};

void localCfg(String& url) {
  if (cfgLock) xSemaphoreTake(cfgLock, portMAX_DELAY);
  url = localUrl;
  if (cfgLock) xSemaphoreGive(cfgLock);
}

// localBase == nullptr: OpenRouter over TLS. Otherwise the TARS server at that address over plain HTTP.
void startRequest(const char* path, const String* localBase = nullptr) {
  if (localBase) {
    http.begin(plain, *localBase + path);
    http.setReuse(false);  // a LAN handshake is a few ms, and a stale kept-alive socket would only cost a retry
    http.setConnectTimeout(3000);  // a sleeping or switched-off Mac should fail fast
    http.setTimeout(90000);        // speech to text + the model + the first sentence of speech can take a while on the Mac
    http.addHeader("Content-Type", "application/json");
#ifdef TARS_SERVER_TOKEN
    http.addHeader("Authorization", String("Bearer ") + TARS_SERVER_TOKEN);
#endif
    return;
  }
  http.begin(client, String(API) + path);
  http.setReuse(true);
  http.setConnectTimeout(10000);
  http.setTimeout(30000);
  http.addHeader("Authorization", String("Bearer ") + OPENROUTER_API_KEY);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Title", "TARS");
}

// 16 kHz mono PCM -> 8 kHz WAV (44-byte header + data), in PSRAM. Averaging sample pairs halves the
// upload and acts as a low-pass; 4 kHz of bandwidth is plenty for transcribing speech.
// full = keep the 16 kHz the mic records (the Mac's Whisper hears better and the LAN has bandwidth to spare).
uint8_t* makeWav(const int16_t* pcm16k, size_t samples16k, size_t& wavLen, bool full = false) {
  const size_t samples = full ? samples16k : samples16k / 2;
  const uint32_t dataLen = samples * 2, rate = full ? 16000 : UPLOAD_SAMPLE_RATE;
  wavLen = 44 + dataLen;
  uint8_t* w = (uint8_t*)ps_malloc(wavLen);
  if (!w) return nullptr;
  auto u32 = [&](size_t o, uint32_t v) { memcpy(w + o, &v, 4); };
  auto u16 = [&](size_t o, uint16_t v) { memcpy(w + o, &v, 2); };
  memcpy(w, "RIFF", 4); u32(4, 36 + dataLen); memcpy(w + 8, "WAVEfmt ", 8);
  u32(16, 16); u16(20, 1); u16(22, 1); u32(24, rate); u32(28, rate * 2); u16(32, 2); u16(34, 16);
  memcpy(w + 36, "data", 4); u32(40, dataLen);
  int16_t* dst = (int16_t*)(w + 44);
  if (full) memcpy(dst, pcm16k, dataLen);
  else for (size_t i = 0; i < samples; i++) dst[i] = ((int)pcm16k[2 * i] + pcm16k[2 * i + 1]) / 2;
  return w;
}

void buildRequest(JsonDocument& doc, const Job& j) {
  doc["model"] = LLM_MODEL;
  doc["max_tokens"] = LLM_MAX_TOKENS;
  doc["reasoning"]["effort"] = "minimal";  // lowest latency; replies are short and need no deliberation

  JsonArray msgs = doc["messages"].to<JsonArray>();
  JsonObject sys = msgs.add<JsonObject>();
  sys["role"] = "system";
  const String persona = Settings::persona();
  // An older persona.txt already has its own "Output:" section; otherwise add the cloud output rules.
  sys["content"] = persona.indexOf("Output:") >= 0 ? persona : persona + "\n" + CLOUD_RULES;
  for (int i = 0; i < histCount; i++) {
    JsonObject u = msgs.add<JsonObject>();
    u["role"] = "user";
    u["content"] = histUser[i];
    JsonObject b = msgs.add<JsonObject>();
    b["role"] = "assistant";
    b["content"] = histBot[i];
  }
  JsonObject user = msgs.add<JsonObject>();
  user["role"] = "user";
  if (j.kind == Job::Look || j.kind == Job::Photo) {
    JsonArray parts = user["content"].to<JsonArray>();
    JsonObject t = parts.add<JsonObject>();
    t["type"] = "text";
    if (j.kind == Job::Look) {
      t["text"] = String("You just took a picture with your camera (attached). The user asked: \"") + j.text +
                  "\". Answer as TARS from what you can actually see, in your usual short deadpan style. Set look to false.";
    } else {
      t["text"] = String("The user sent you this photo") + (j.text.isEmpty() ? String(".") : String(" with the caption: \"") + j.text + "\".") +
                  " Describe it or answer as TARS. Set look to false. In \"heard\" repeat the caption.";
    }
    JsonObject im = parts.add<JsonObject>();
    im["type"] = "image_url";
    im["image_url"]["url"] = String("data:image/jpeg;base64,") + IMAGE_TOKEN;
  } else if (j.kind == Job::Audio) {
    JsonArray parts = user["content"].to<JsonArray>();
    JsonObject t = parts.add<JsonObject>();
    t["type"] = "text";
    t["text"] = "The user spoke to you (audio attached). Transcribe it in \"heard\" and answer as TARS.";
    JsonObject a = parts.add<JsonObject>();
    a["type"] = "input_audio";
    a["input_audio"]["data"] = AUDIO_TOKEN;
    a["input_audio"]["format"] = "wav";
  } else {
    user["content"] = j.text;
  }

  JsonObject fmt = doc["response_format"].to<JsonObject>();
  fmt["type"] = "json_schema";
  JsonObject js = fmt["json_schema"].to<JsonObject>();
  js["name"] = "tars_reply";
  js["strict"] = true;
  JsonObject schema = js["schema"].to<JsonObject>();
  schema["type"] = "object";
  schema["additionalProperties"] = false;
  JsonObject props = schema["properties"].to<JsonObject>();
  props["heard"]["type"] = "string";
  props["text"]["type"] = "string";
  props["look"]["type"] = "boolean";
  props["emotion"]["type"] = "string";
  JsonArray en = props["emotion"]["enum"].to<JsonArray>();
  for (uint8_t i = 0; i < static_cast<uint8_t>(Emotion::Count); i++) {
    Emotion e = static_cast<Emotion>(i);
    if (e != Emotion::Listening && e != Emotion::Scanning) en.add(Eyes::name(e));
  }
  JsonArray req = schema["required"].to<JsonArray>();
  req.add("heard"); req.add("emotion"); req.add("text"); req.add("look");
}

Chord chordFor(Emotion e, bool& has) {
  has = true;
  switch (e) {
    case Emotion::Happy:
    case Emotion::Laughing:
    case Emotion::Love: return Chord::Happy;
    case Emotion::Sad: return Chord::Sad;
    case Emotion::Surprised:
    case Emotion::Scared: return Chord::Surprised;
    case Emotion::Curious:
    case Emotion::Confused:
    case Emotion::Skeptical: return Chord::Question;
    case Emotion::Thinking: return Chord::Thinking;
    default: has = false; return Chord::Hello;
  }
}

// Splices a base64-encoded blob into the serialized request where `token` sits (audio and pictures are too big for
// ArduinoJson). Without a blob the serialized JSON is returned as it is. The result is in PSRAM; the caller frees it.
uint8_t* serializeBody(const JsonDocument& doc, const char* token, const uint8_t* blob, size_t blobLen, size_t& bodyLen) {
  const size_t jsonLen = measureJson(doc);
  char* tmp = (char*)ps_malloc(jsonLen + 1);
  if (!tmp) { Serial.println("brain: out of PSRAM"); return nullptr; }
  serializeJson(doc, tmp, jsonLen + 1);
  if (!token) { bodyLen = jsonLen; return (uint8_t*)tmp; }
  char* at = blob ? strstr(tmp, token) : nullptr;
  if (!blob || !at) { free(tmp); Serial.println("brain: attachment prep failed"); return nullptr; }
  const size_t b64cap = 4 * ((blobLen + 2) / 3) + 1;
  size_t b64len = 0;
  const size_t prefix = at - tmp, suffix = jsonLen - prefix - strlen(token);
  uint8_t* body = (uint8_t*)ps_malloc(prefix + b64cap + suffix);
  if (!body) { free(tmp); Serial.println("brain: out of PSRAM"); return nullptr; }
  memcpy(body, tmp, prefix);
  mbedtls_base64_encode(body + prefix, b64cap, &b64len, blob, blobLen);
  memcpy(body + prefix + b64len, at + strlen(token), suffix);
  bodyLen = prefix + b64len + suffix;
  free(tmp);
  return body;
}

// OpenRouter chat completion (cloud brain).
Err chat(const Job& j, Reply& out) {
  const uint32_t tStart = millis();
  lastWasLocal = false;
  JsonDocument doc;
  buildRequest(doc, j);

  uint8_t* wav = nullptr;
  const uint8_t* blob = nullptr;
  size_t blobLen = 0;
  const char* token = nullptr;
  if (j.kind == Job::Audio) {
    wav = makeWav(j.pcm, j.samples, blobLen, false);
    blob = wav;
    token = AUDIO_TOKEN;
  } else if (j.kind == Job::Look || j.kind == Job::Photo) {
    blob = j.img;
    blobLen = j.imgLen;
    token = IMAGE_TOKEN;
  }
  size_t bodyLen = 0;
  uint8_t* body = serializeBody(doc, token, blob, blobLen, bodyLen);
  free(wav);
  if (!body) return Err::Internal;

  const uint32_t t0 = millis();
  startRequest("/chat/completions");
  const bool wasConnected = client.connected();
  int code = http.POST(body, bodyLen);
  const uint32_t tPost = millis();
  String resp = code > 0 ? http.getString() : String();
  http.end();
  free(body);
  const uint32_t ms = millis() - t0;
  Serial.printf("LLM cloud timing: prep %lu ms | POST %u KB, upload + model %lu ms | read reply %lu ms | conn %s | RSSI %d\n",
                (unsigned long)(t0 - tStart), (unsigned)(bodyLen / 1024), (unsigned long)(tPost - t0),
                (unsigned long)(millis() - tPost), wasConnected ? "reused" : "new", WiFi.RSSI());

  if (code != 200) {
    Serial.printf("LLM error: HTTP %d (%s)\n%s\n", code, code < 0 ? HTTPClient::errorToString(code).c_str() : "",
                  resp.substring(0, 300).c_str());
    Store::event("LLM error (cloud): HTTP %d %s, internal RAM free %u KB, largest block %u KB", code, code < 0 ? HTTPClient::errorToString(code).c_str() : "",
                 (unsigned)TlsMem::freeKb(), (unsigned)TlsMem::largestKb());
    return classify(code);
  }
  JsonDocument r;
  if (deserializeJson(r, resp)) { Serial.println("LLM: bad response JSON"); return Err::BadReply; }
  const char* content = r["choices"][0]["message"]["content"];
  JsonDocument c;
  if (!content || deserializeJson(c, content)) {
    Serial.printf("LLM: reply was not the expected JSON: %s\n", content ? content : "(empty)");
    return Err::BadReply;
  }
  out.heard = c["heard"].as<String>();
  out.text = c["text"].as<String>();
  out.look = c["look"] | false;
  if (!Eyes::parse(c["emotion"].as<String>(), out.emotion)) out.emotion = Emotion::Neutral;
  Serial.printf("LLM cloud %lu ms | tokens in %d out %d | cost $%.5f\n", (unsigned long)ms,
                r["usage"]["prompt_tokens"].as<int>(), r["usage"]["completion_tokens"].as<int>(),
                r["usage"]["cost"].as<float>());
  return out.text.isEmpty() ? Err::BadReply : Err::Ok;
}

// One POST to the TARS server's agent endpoints, retried once when the network or the server hiccups.
// The caller guarantees a retry is harmless: /agent has not run anything yet, and a replayed /agent/confirm only
// fails with 404 (the turn is consumed), it never repeats a hardware action.
Err agentPost(const char* path, const uint8_t* body, size_t len, JsonDocument& r) {
  String lurl;
  localCfg(lurl);
  Err e = Err::Internal;
  for (int attempt = 0; attempt < 2; attempt++) {
    const uint32_t t0 = millis();
    startRequest(path, &lurl);
    int code = http.POST((uint8_t*)body, len);
    const uint32_t tPost = millis();
    String resp = code > 0 ? http.getString() : String();
    http.end();
    Serial.printf("agent %s: POST %u KB, %lu ms to the answer | RSSI %d | HTTP %d\n", path, (unsigned)(len / 1024),
                  (unsigned long)(tPost - t0), WiFi.RSSI(), code);
    if (code == 200) {
      if (deserializeJson(r, resp)) { Serial.println("agent: bad response JSON"); return Err::BadReply; }
      return Err::Ok;
    }
    Serial.printf("agent error: HTTP %d (%s)\n%s\n", code, code < 0 ? HTTPClient::errorToString(code).c_str() : "", resp.substring(0, 300).c_str());
    Store::event("agent %s error: HTTP %d %s", path, code, code < 0 ? HTTPClient::errorToString(code).c_str() : "");
    e = classify(code);
    if (!transient(e)) break;
    vTaskDelay(pdMS_TO_TICKS(600));
  }
  return e;
}

void readAnswer(JsonVariantConst r, Reply& out) {
  out.text = r["reply"].as<String>();
  if (!Eyes::parse(r["emotion"].as<String>(), out.emotion)) out.emotion = Emotion::Neutral;
  out.priv = r["private"] | false;
  memCount = r["memories"] | memCount;
}

// Local brain: the whole turn is at most two WiFi requests. Request 1 sends the persona, the tool list, the sensor
// snapshot and the user's words; if the model wants hardware, the tools run here and request 2 reports what happened.
Err agentTurn(const Job& j, bool remote, Reply& out) {
  lastWasLocal = true;
  const uint32_t tStart = millis();
  JsonDocument doc;
  doc["session"] = LOCAL_SESSION;
  doc["system"] = Agent::system();
  doc["tools"] = serialized(Agent::toolsJson());
  JsonArray em = doc["emotions"].to<JsonArray>();
  for (uint8_t i = 0; i < static_cast<uint8_t>(Emotion::Count); i++) {
    Emotion e = static_cast<Emotion>(i);
    if (e != Emotion::Listening && e != Emotion::Scanning) em.add(Eyes::name(e));
  }
  Agent::snapshot(doc["snapshot"].to<JsonObject>(), remote ? "chat" : j.kind == Job::Audio ? "voice" : "console");

  uint8_t* wav = nullptr;
  const uint8_t* blob = nullptr;
  size_t blobLen = 0;
  const char* token = nullptr;
  if (j.kind == Job::Audio) {
    doc["audio"] = AUDIO_TOKEN;
    wav = makeWav(j.pcm, j.samples, blobLen, true);  // 16 kHz: the Mac's Whisper hears better and the LAN has bandwidth to spare
    blob = wav;
    token = AUDIO_TOKEN;
  } else if (j.kind == Job::Photo) {
    doc["prompt"] = String("The user sent you this photo") + (j.text.isEmpty() ? String(".") : String(" with the caption: \"") + j.text + "\".") +
                    " Describe it or answer as TARS.";
    doc["heard"] = j.text.isEmpty() ? String("[photo]") : String("[photo] ") + j.text;
    doc["image"] = IMAGE_TOKEN;
    blob = j.img;
    blobLen = j.imgLen;
    token = IMAGE_TOKEN;
  } else {
    doc["prompt"] = j.text;
  }
  size_t bodyLen = 0;
  uint8_t* body = serializeBody(doc, token, blob, blobLen, bodyLen);
  free(wav);
  if (!body) return Err::Internal;

  JsonDocument r1;
  Err e = agentPost("/agent", body, bodyLen, r1);
  free(body);
  if (e != Err::Ok) return e;

  out.heard = r1["heard"].as<String>();
  readAnswer(r1, out);
  JsonArray calls = r1["tool_calls"];
  if (calls.isNull() || calls.size() == 0) {
    Serial.printf("LLM local %lu ms | %d fact(s) remembered\n", (unsigned long)(millis() - tStart), memCount);
    return out.text.isEmpty() ? Err::BadReply : Err::Ok;
  }

  // Hardware phase: nothing here touches the network.
  const String pid = r1["pending_id"].as<String>();
  Serial.printf("agent: %u tool call(s) requested\n", (unsigned)calls.size());
  JsonDocument d2;
  d2["pending_id"] = pid;
  JsonArray results = d2["results"].to<JsonArray>();
  const uint8_t* jpg = nullptr;
  size_t jpgLen = 0;
  for (JsonObject c : calls) {
    const String name = c["name"].as<String>();
    Agent::Outcome o;
    if (jpg && name == "take_photo") {
      o.ok = true;
      o.result = "the picture was already taken for this turn";
    } else {
      o = Agent::run(name, c["arguments"], remote);
      if (o.jpg) { jpg = o.jpg; jpgLen = o.jpgLen; }
    }
    JsonObject res = results.add<JsonObject>();
    res["id"] = c["id"];
    res["name"] = name;
    res["ok"] = o.ok;
    res["result"] = o.result;
  }
  if (jpg) d2["image"] = IMAGE_TOKEN;

  size_t len2 = 0;
  uint8_t* body2 = serializeBody(d2, jpg ? IMAGE_TOKEN : nullptr, jpg, jpgLen, len2);
  if (!body2) { if (jpg) Camera::release(); return Err::Internal; }
  JsonDocument r2;
  e = agentPost("/agent/confirm", body2, len2, r2);
  free(body2);
  if (e != Err::Ok) { if (jpg) Camera::release(); return e; }

  readAnswer(r2, out);
  if (jpg) {
    if (remote) { out.jpg = jpg; out.jpgLen = jpgLen; }  // the caller sends it to the chat and releases the camera
    else Camera::release();
  }
  Serial.printf("LLM local %lu ms (2 requests) | %d fact(s) remembered\n", (unsigned long)(millis() - tStart), memCount);
  return out.text.isEmpty() ? Err::BadReply : Err::Ok;
}

constexpr const char* HISTORY_FILE = "/tars/history.json";

Store::Written histWritten;
bool histPending = false;

void saveHistory() {
  if (!Store::ready()) return;
  JsonDocument d;
  JsonArray a = d["turns"].to<JsonArray>();
  for (int i = 0; i < histCount; i++) {
    JsonObject t = a.add<JsonObject>();
    t["u"] = histUser[i];
    t["b"] = histBot[i];
  }
  String out;
  serializeJson(d, out);
  histWritten = Store::replaceTracked(HISTORY_FILE, out);
  histPending = true;
}

// Called once the answer is out, so the read-back never delays the reply. Logs "verify: /tars/history.json ..." either way.
void verifyHistory() {
  if (!histPending) return;
  histPending = false;
  Store::verify(HISTORY_FILE, histWritten);
}

void loadHistory() {
  size_t len;
  char* txt = Store::read(HISTORY_FILE, len);
  if (!txt) return;
  JsonDocument d;
  if (!deserializeJson(d, txt)) {
    JsonArray a = d["turns"].as<JsonArray>();
    const int skip = max(0, (int)a.size() - histLimit);
    histCount = 0;
    int i = 0;
    for (JsonObject t : a) {
      if (i++ < skip) continue;
      histUser[histCount] = t["u"].as<String>();
      histBot[histCount] = t["b"].as<String>();
      histCount++;
    }
    Serial.printf("brain: %d earlier turn(s) restored\n", histCount);
  }
  free(txt);
}

void trimHistory() {
  while (histCount > histLimit) {
    for (int i = 1; i < histCount; i++) { histUser[i - 1] = histUser[i]; histBot[i - 1] = histBot[i]; }
    histCount--;
  }
}

void pushHistory(const String& user, const String& bot) {
  if (histCount == histLimit) {
    for (int i = 1; i < histLimit; i++) { histUser[i - 1] = histUser[i]; histBot[i - 1] = histBot[i]; }
    histCount--;
  }
  histUser[histCount] = user;
  histBot[histCount] = bot;
  histCount++;
  saveHistory();
}

void waitAudioIdle() {
  while (Audio::busy()) vTaskDelay(pdMS_TO_TICKS(50));
}

Err speak(const String& text, uint32_t t0 = 0) {
  const bool local = useLocal;  // the TARS server speaks in the cloned voice: POST /ask {"say": text}
  String lurl;
  if (local) localCfg(lurl);
  lastWasLocal = local;
  const uint32_t rate = local ? 24000 : ttsRate;
  JsonDocument doc;
  if (local) {
    doc["say"] = text;
    doc["format"] = "pcm";
  } else {
    doc["model"] = ttsModel;
    doc["input"] = text;
    if (!ttsVoice.isEmpty()) doc["voice"] = ttsVoice;
    doc["instructions"] = "Speak as a deep, gravelly, slow-talking military robot. Flat monotone, low pitch, almost no inflection, measured pace with dry pauses between sentences. Calm and deadpan; no warmth, no excitement, nothing theatrical.";
    doc["response_format"] = "pcm";
  }
  String body;
  serializeJson(doc, body);

  const uint32_t t0Req = millis();
  startRequest(local ? "/ask" : "/audio/speech", local ? &lurl : nullptr);
  int code = http.POST(body);
  BufSink sink((uint8_t*)ttsBuf, TTS_BUF_BYTES);
  sink.rate = rate;
  sink.t0 = t0;
  const uint32_t tHeaders = millis() - t0Req;
  if (code == 200) {
    http.writeToStream(&sink);
  } else {
    String err = code > 0 ? http.getString() : HTTPClient::errorToString(code);
    Serial.printf("TTS error: HTTP %d\n%s\n", code, err.substring(0, 300).c_str());
    Store::event("TTS error: HTTP %d", code);
  }
  http.end();
  if (code != 200) return classify(code);
  if (sink.len < 2) { if (sink.started) Audio::streamEnd(); return Err::BadReply; }
  if (!sink.started) {  // very short clip: never reached the prebuffer size
    sink.started = true;
    Audio::streamBegin(ttsBuf, rate);
  }
  Audio::streamAppend(sink.len / 2);
  Audio::streamEnd();
  Serial.printf("TTS first byte %lu ms, done %lu ms | %u bytes (%.1f s at %u Hz)\n", (unsigned long)tHeaders,
                (unsigned long)(millis() - t0Req), (unsigned)sink.len, sink.len / 2.0f / rate, (unsigned)rate);
  Store::event("tts: first byte %lu ms, done %lu ms, %.1f s of audio, voice starts %lu ms after the request", (unsigned long)tHeaders,
               (unsigned long)(millis() - t0Req), sink.len / 2.0f / rate, t0 ? (unsigned long)(millis() - t0) : 0UL);
  return Err::Ok;
}

const char* errText(Err e) {
  switch (e) {
    case Err::Network:   return lastWasLocal ? "The local model on the Mac is not answering. Switch to the cloud brain with /llm cloud." : "Network problem, try again.";
    case Err::Server:    return lastWasLocal ? "The local model server had an error, try again or use /llm cloud." : "The model server had an error, try again.";
    case Err::RateLimit: return "Rate limited, wait a moment.";
    case Err::Auth:      return "API key rejected.";
    case Err::Credits:   return "Out of OpenRouter credits.";
    case Err::BadReply:  return "I got an unusable reply from the model.";
    default:             return "Something went wrong.";
  }
}

Brain::Exchange lastEx{0, "", "", Emotion::Neutral, true};
SemaphoreHandle_t exLock = nullptr;
void setExchange(const String& heard, const String& text, Emotion e, bool ok) {
  if (!exLock) exLock = xSemaphoreCreateMutex();
  xSemaphoreTake(exLock, portMAX_DELAY);
  lastEx.seq++;
  lastEx.heard = heard;
  lastEx.text = text;
  lastEx.emotion = e;
  lastEx.ok = ok;
  xSemaphoreGive(exLock);
}

// TARS cannot talk when the cloud is unreachable, so errors are shown with eyes and chords only.
void fail(Err e) {
  const char* why = "unknown problem";
  Emotion eyes = Emotion::Confused;
  Chord chord = Chord::Sad;
  switch (e) {
    case Err::Network:   why = lastWasLocal ? "cannot reach the local model (is the Mac awake? try: llm cloud)" : "network problem (timeout or connection lost)"; chord = Chord::Question; break;
    case Err::Server:    why = lastWasLocal ? "local model server error, try again" : "OpenRouter server error, try again"; chord = Chord::Question; break;
    case Err::RateLimit: why = "rate limited, wait a moment"; chord = Chord::Question; break;
    case Err::Auth:      why = "API key rejected: check OPENROUTER_API_KEY"; eyes = Emotion::Sad; break;
    case Err::Credits:   why = "out of OpenRouter credits"; eyes = Emotion::Sad; break;
    case Err::BadReply:  why = "unusable reply from the model"; break;
    default: break;
  }
  Serial.printf("brain: failed, %s\n", why);
  Store::event("error: %s", why);
  Eyes::set(eyes);
  Audio::play(chord);
  waitAudioIdle();
  vTaskDelay(pdMS_TO_TICKS(1200));  // let the expression read before going back to neutral
  Eyes::set(Emotion::Neutral);
}

// Shared error exit: the speaker for local jobs, a message back to the chat for remote ones.
void failJob(Err e, bool remote) {
  setExchange(job.kind == Job::Audio ? String() : job.text, errText(e), Emotion::Neutral, false);
  if (remote) {
    Serial.printf("brain: remote request failed, %s\n", errText(e));
    Store::event("remote error: %s", errText(e));
    job.onReply(errText(e), Emotion::Neutral, false, nullptr, 0);
    Eyes::set(Emotion::Confused);
    vTaskDelay(pdMS_TO_TICKS(1200));
    Eyes::set(Emotion::Neutral);
  } else {
    fail(e);
  }
  stateNow = Brain::State::Idle;
}

Err chatRetry(const Job& j, Reply& r) {
  Err e = chat(j, r);
  if (transient(e)) { Serial.println("brain: retrying once"); vTaskDelay(pdMS_TO_TICKS(600)); e = chat(j, r); }
  return e;
}

void process() {
  Settings::applyPending();  // a reloaded persona.txt takes effect between requests
  stateNow = Brain::State::Thinking;
  Err e = Err::Ok;
  if (job.kind == Job::Say) {
    e = speak(job.text, job.t0);
    if (transient(e)) { vTaskDelay(pdMS_TO_TICKS(600)); e = speak(job.text, job.t0); }
    if (e != Err::Ok) {
      if (job.onReply) {  // an alert: no sad chime, the caller sends the text some other way
        Serial.printf("brain: spoken alert failed (%s)\n", errText(e));
        Store::event("alert speech failed: %s", errText(e));
        job.onReply(job.text, Emotion::Neutral, false, nullptr, 0);
        Eyes::set(Emotion::Neutral);
      } else {
        fail(e);
      }
      stateNow = Brain::State::Idle;
      return;
    }
  } else {
    const bool remote = job.onReply != nullptr;
    Eyes::set(Emotion::Thinking);
    if (!remote) Audio::play(Chord::Thinking);
    Reply r;
    const bool local = useLocal;
    e = local ? agentTurn(job, remote, r) : chatRetry(job, r);
    if (e != Err::Ok) { failJob(e, remote); return; }

    const uint8_t* jpg = r.jpg;  // local: a take_photo tool already grabbed it
    size_t len = r.jpgLen;
    bool shot = remote && jpg;  // a remote reply gets the frame too, so it stays held until the reply is handed over
    // Cloud: the model asked to look, so take a picture and answer again with the image attached.
    if (!local && r.look && (job.kind == Job::Text || job.kind == Job::Audio)) {
      const String heard = job.kind == Job::Audio ? r.heard : job.text;
      Serial.printf("brain: looking (\"%s\")\n", heard.c_str());
      Eyes::set(Emotion::Scanning);
      if (!remote) Audio::play(Chord::Shutter);
      if (!Camera::capture(jpg, len)) {
        Store::event("camera: capture failed");
        r.text = "My camera is not responding.";
        r.emotion = Emotion::Sad;
        r.heard = heard;
      } else {
        Job lj = job;
        lj.kind = Job::Look;
        lj.text = heard;
        lj.img = jpg;
        lj.imgLen = len;
        Reply r2;
        Err e2 = chatRetry(lj, r2);
        if (!remote || e2 != Err::Ok) Camera::release();
        if (e2 != Err::Ok) { failJob(e2, remote); return; }
        r2.heard = heard;
        r = r2;
        shot = remote;
      }
    }

    Serial.printf("heard: \"%s\"\nTARS [%s]: %s\n", r.heard.c_str(), Eyes::name(r.emotion), r.text.c_str());
    Store::convo("%s: \"%s\" -> [%s] \"%s\" (%lu ms since the request, %d dBm)", remote ? "chat" : job.kind == Job::Audio ? "voice" : "text",
                 (job.kind == Job::Photo ? job.text : r.heard).c_str(), Eyes::name(r.emotion), r.text.c_str(), (unsigned long)(millis() - job.t0),
                 WiFi.RSSI());
    setExchange(job.kind == Job::Audio || job.kind == Job::Text ? r.heard : job.text, r.text, r.emotion, true);
    // An answer built from the calendar never enters the history: that history goes to OpenRouter if you switch to the cloud brain.
    pushHistory(r.priv ? String("[calendar question]") : job.kind == Job::Audio ? r.heard : job.kind == Job::Photo ? String("[photo] ") + job.text : job.text,
                r.priv ? String("[answered from the calendar, not kept]") : r.text);
    Eyes::set(r.emotion);
    if (remote) {  // the reply goes to the chat; the face still reacts, the speaker stays silent
      job.onReply(r.text, r.emotion, true, shot ? jpg : nullptr, shot ? len : 0);
      if (shot) Camera::release();
      verifyHistory();
      vTaskDelay(pdMS_TO_TICKS(1500));
      Eyes::set(Emotion::Neutral);
      stateNow = Brain::State::Idle;
      return;
    }
    bool has;
    Chord c = chordFor(r.emotion, has);
    if (has) Audio::play(c);
    e = speak(r.text, job.t0);
    if (transient(e)) { vTaskDelay(pdMS_TO_TICKS(600)); e = speak(r.text, job.t0); }
    if (e != Err::Ok) { fail(e); stateNow = Brain::State::Idle; return; }
  }
  stateNow = Brain::State::Speaking;
  waitAudioIdle();
  verifyHistory();
  Eyes::set(Emotion::Neutral);
  stateNow = Brain::State::Idle;
}

void workerTask(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (warmReq) {  // open the TLS connection now so the request doesn't pay the handshake
      warmReq = false;
      if (WiFi.status() == WL_CONNECTED && !client.connected()) {
        const uint32_t t = millis();
        startRequest("/key");  // tiny authenticated GET: same HTTPClient state as a real call, so the connection is reused
        int c = http.GET();
        if (c > 0) http.getString();
        http.end();
        Serial.printf("TLS warm in %lu ms (HTTP %d)\n", (unsigned long)(millis() - t), c);
      }
    }
    if (!jobBusy) continue;
    process();
    job.text = String();
    jobBusy = false;
  }
}

bool submit(Job::Kind kind, const String& text, const int16_t* pcm, size_t samples, Brain::ReplyFn onReply = nullptr,
            const uint8_t* img = nullptr, size_t imgLen = 0) {
  if (!worker) return false;
  const bool remote = onReply != nullptr;  // callers retry remote jobs, so stay quiet
  if (jobBusy || Audio::busy()) { if (!remote) Serial.println("brain busy"); return false; }
  if (!Brain::online()) {
    if (!remote) { Serial.println("offline: WiFi not connected"); Audio::play(Chord::Sad); }
    return false;
  }
  job.kind = kind;
  job.onReply = onReply;
  job.t0 = millis();
  job.text = text;
  job.pcm = pcm;
  job.samples = samples;
  job.img = img;
  job.imgLen = imgLen;
  jobBusy = true;
  xTaskNotifyGive(worker);
  return true;
}
}  // namespace

namespace Brain {
bool begin() {
  cfgLock = xSemaphoreCreateMutex();
  ttsBuf = (int16_t*)ps_malloc(TTS_BUF_BYTES);
  if (!ttsBuf) { Serial.println("Brain: PSRAM allocation failed"); return false; }
  client.setCACertBundle(rootca_crt_bundle_start, rootca_crt_bundle_end - rootca_crt_bundle_start);

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // modem sleep adds tens of ms of latency per packet
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  Serial.print("WiFi connecting");
  for (uint32_t t = millis(); WiFi.status() != WL_CONNECTED && millis() - t < 15000;) {
    delay(250);
    Serial.print('.');
  }
  if (WiFi.status() == WL_CONNECTED) Serial.printf(" connected, IP %s, RSSI %d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  else Serial.println(" failed (will keep retrying in the background)");

  loadHistory();
  xTaskCreatePinnedToCore(workerTask, "brain", 20480, nullptr, 1, &worker, 0);
  return true;
}

bool online() { return WiFi.status() == WL_CONNECTED; }
State state() { return stateNow; }

// Called from loop(): reconnects WiFi with exponential backoff and shows offline/back-online.
void tick() {
  static bool up = true, announced = false;
  static uint32_t downSince = 0, lastTry = 0, backoff = 3000;
  const uint32_t now = millis();
  if (online()) {
    if (!up) {
      up = true;
      backoff = 3000;
      Serial.printf("WiFi back, IP %s\n", WiFi.localIP().toString().c_str());
      if (announced) {
        announced = false;
        Audio::play(Chord::Happy);
        Eyes::set(Emotion::Neutral);
      }
    }
    return;
  }
  if (up) { up = false; downSince = lastTry = now; Serial.println("WiFi lost, reconnecting..."); }
  if (!announced && now - downSince > 8000 && !busy()) {
    announced = true;
    Eyes::set(Emotion::Sad);
    Audio::play(Chord::Sad);
  }
  if (now - lastTry > backoff) {
    lastTry = now;
    backoff = min<uint32_t>(backoff * 2, 30000);
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
}
bool busy() { return jobBusy || Audio::busy(); }
void prewarm() {
  if (!worker || jobBusy) return;
  if (useLocal) return;  // the local brain is plain HTTP: a TLS handshake here only wastes ~35 KB of internal RAM and fails (-32512)
  warmReq = true;
  xTaskNotifyGive(worker);
}
void askText(const String& text) { submit(Job::Text, text, nullptr, 0); }
bool askTextRemote(const String& text, ReplyFn onReply) { return submit(Job::Text, text, nullptr, 0, onReply); }
bool askPhotoRemote(const uint8_t* jpeg, size_t len, const String& caption, ReplyFn onReply) {
  return submit(Job::Photo, caption, nullptr, 0, onReply, jpeg, len);
}
void askAudio(const int16_t* pcm, size_t samples) { submit(Job::Audio, "", pcm, samples); }
void say(const String& text) { submit(Job::Say, text, nullptr, 0); }
bool sayNotify(const String& text, ReplyFn onFail) { return submit(Job::Say, text, nullptr, 0, onFail); }

void setTts(const String& model, uint32_t rate, const String& voice) {
  ttsModel = model;
  ttsRate = rate;
  ttsVoice = !voice.isEmpty() ? voice : model.startsWith("google/") ? String(TTS_VOICE) : String();
  Serial.printf("TTS -> %s at %u Hz, voice '%s'\n", ttsModel.c_str(), (unsigned)ttsRate, ttsVoice.c_str());
}

void getTts(String& model, uint32_t& rate, String& voice) {
  model = ttsModel;
  rate = ttsRate;
  voice = ttsVoice;
}

void setLocal(bool on) {
  if (on != useLocal) Store::event("brain: %s", on ? "local (Ollama)" : "cloud (OpenRouter)");
  useLocal = on;
}
bool local() { return useLocal; }

bool setLocalServer(const String& urlIn) {
  String url = urlIn;
  url.trim();
  while (url.endsWith("/")) url.remove(url.length() - 1);
  if (!url.startsWith("http://") || url.length() < 12) return false;  // the plain client cannot speak TLS
  if (cfgLock) xSemaphoreTake(cfgLock, portMAX_DELAY);
  localUrl = url;
  if (cfgLock) xSemaphoreGive(cfgLock);
  return true;
}

void getLocalServer(String& url) { localCfg(url); }

namespace {
// One short blocking call to the TARS server on its own connection, so it is safe next to a running request.
// Returns the HTTP code (<= 0 = could not connect); the JSON reply, if any, goes to `out`.
int serverCall(const char* path, const String* body, JsonDocument& out, uint32_t timeoutMs = 5000) {
  String url;
  localCfg(url);
  if (!Brain::online()) return -1;
  WiFiClient c;
  HTTPClient h;
  h.begin(c, url + path);
  h.setConnectTimeout(3000);
  h.setTimeout(timeoutMs);
  h.addHeader("Content-Type", "application/json");
#ifdef TARS_SERVER_TOKEN
  h.addHeader("Authorization", String("Bearer ") + TARS_SERVER_TOKEN);
#endif
  const int code = body ? h.POST(*body) : h.GET();
  if (code > 0) deserializeJson(out, h.getStream());
  h.end();
  return code;
}
}  // namespace

int serverGet(const char* path, JsonDocument& out, uint32_t timeoutMs) { return serverCall(path, nullptr, out, timeoutMs); }

// GET /health on the TARS server: reachable, and how many facts it remembers.
bool probeLocal(String& message) {
  String url;
  localCfg(url);
  if (!online()) { message = "WiFi is offline"; return false; }
  JsonDocument d;
  const uint32_t t0 = millis();
  const int code = serverCall("/health", nullptr, d, 4000);
  const uint32_t ms = millis() - t0;
  if (code != 200) {
    message = code <= 0 ? String("cannot reach ") + url + " (is tars_server.py running?)" : String("HTTP ") + code + " from " + url;
    return false;
  }
  memCount = d["memories_stored"] | memCount;
  message = String("TARS server reachable in ") + ms + " ms, " + memCount + " fact(s) remembered";
  return true;
}

int memoryCount() { return memCount; }

// The Mac's long-term memory is the only one. Facts come back oldest first; the numbers are the ones forget uses.
bool memoryList(String& joined, int& count) {
  JsonDocument d;
  if (serverCall("/memory", nullptr, d) != 200) return false;
  joined = "";
  count = 0;
  for (JsonVariant f : d["facts"].as<JsonArray>()) {
    joined += (count ? "\n" : "") + f.as<String>();
    count++;
  }
  memCount = count;
  return true;
}

String memoryNumbered() {
  String joined;
  int n;
  if (!memoryList(joined, n)) return "Cannot reach the TARS server on the Mac.\n";
  if (!n) return "Nothing remembered yet.\n";
  String out;
  int i = 1, from = 0;
  while (from <= (int)joined.length()) {
    int nl = joined.indexOf('\n', from);
    if (nl < 0) nl = joined.length();
    out += String(i++) + ". " + joined.substring(from, nl) + "\n";
    from = nl + 1;
  }
  return out;
}

int memoryForget(const String& which) {  // 1 = done, 0 = no such number, -1 = server not reachable
  JsonDocument b;
  if (which == "all") b["n"] = "all";
  else b["n"] = which.toInt();
  String body;
  serializeJson(b, body);
  JsonDocument d;
  const int code = serverCall("/memory/forget", &body, d);
  if (code == 200) { memCount = d["count"] | memCount; Store::event("memory: forgot %s", which.c_str()); return 1; }
  return code == 404 || code == 422 ? 0 : -1;
}

void setHistoryTurns(int n) {
  histLimit = constrain(n, 1, HISTORY_MAX_TURNS);
  trimHistory();
}
int historyTurns() { return histLimit; }

void clearHistory() {
  histCount = 0;
  for (int i = 0; i < HISTORY_MAX_TURNS; i++) histUser[i] = histBot[i] = String();
  saveHistory();
  verifyHistory();
  JsonDocument d, b;
  b["session"] = LOCAL_SESSION;
  String body;
  serializeJson(b, body);
  serverCall("/history/clear", &body, d, 3000);  // best effort: the Mac keeps the conversation in local mode
  Store::event("history: cleared");
}

Exchange lastExchange() {
  if (!exLock) exLock = xSemaphoreCreateMutex();
  xSemaphoreTake(exLock, portMAX_DELAY);
  Exchange copy = lastEx;
  xSemaphoreGive(exLock);
  return copy;
}

void printStatus() {
  static const char* const SN[] = {"idle", "thinking", "speaking"};
  Serial.printf("wifi: %s", online() ? "connected" : "offline");
  if (online()) Serial.printf(" (%s, %d dBm)", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  String lurl;
  localCfg(lurl);
  Serial.printf("\nstate: %s\nbrain: %s (TARS server %s; cloud model %s)\ntts: %s voice %s at %u Hz\nfree heap %u KB, PSRAM %u KB, history %d turns\n", SN[(int)stateNow], useLocal ? "local (Ollama)" : "cloud (OpenRouter)",
                lurl.c_str(), LLM_MODEL, ttsModel.c_str(), ttsVoice.c_str(), (unsigned)ttsRate, ESP.getFreeHeap() / 1024, ESP.getFreePsram() / 1024,
                histCount);
}
}  // namespace Brain
