#include "telegram.h"
#include "secrets.h"

#ifdef TELEGRAM_BOT_TOKEN
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include "yielding_client.h"
#include "tls_mem.h"
#include "audio_out.h"
#include "brain.h"
#include "config.h"
#include "emotion.h"
#include "eyes_controller.h"
#include "settings.h"
#include "storage.h"
#include "web.h"

#ifndef TELEGRAM_ALLOWED_CHAT_ID
#define TELEGRAM_ALLOWED_CHAT_ID 0LL  // setup mode: unknown chats are told their id, nothing else is served
#endif

extern const uint8_t rootca_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t rootca_crt_bundle_end[] asm("_binary_x509_crt_bundle_end");
extern void robotWake();  // main.cpp: resets the sleepy timer

namespace {
const String BASE = String("https://api.telegram.org/bot") + TELEGRAM_BOT_TOKEN;  // never printed
constexpr long long ALLOWED = TELEGRAM_ALLOWED_CHAT_ID;
constexpr int OUTBOX_MAX = 4;
constexpr int PHOTO_MAX_WIDTH = 800;       // Telegram offers 90/320/800/1280 px copies; 800 is plenty for the model
// The upload to the LLM runs at roughly 65 ms per KB on a weak link, so prefer a copy of about 120 KB or less.
constexpr size_t PHOTO_PREFER_BYTES = 120 * 1024;
constexpr size_t PHOTO_MAX_BYTES = 300 * 1024;

YieldingClient client;
HTTPClient http;
SemaphoreHandle_t outLock;
String outbox[OUTBOX_MAX];
int outCount = 0;
uint8_t* photoBuf = nullptr;  // downloaded photo, owned by the brain job until onReply runs
uint8_t* outPhoto = nullptr;  // picture TARS took, waiting to be sent with the reply as its caption
size_t outPhotoLen = 0;
String outPhotoCaption;

// Runs on the brain task: only queues the text, the Telegram task does the network call.
void onReply(const String& text, Emotion e, bool ok, const uint8_t* jpeg, size_t jpegLen) {
  String msg = text;
  if (ok && TELEGRAM_SHOW_EMOTION && e != Emotion::Neutral) msg = String("[") + emotionName(e) + "] " + text;
  uint8_t* copy = jpeg ? (uint8_t*)ps_malloc(jpegLen) : nullptr;  // the camera frame is released right after this call
  if (copy) memcpy(copy, jpeg, jpegLen);
  xSemaphoreTake(outLock, portMAX_DELAY);
  if (copy) {
    free(outPhoto);
    outPhoto = copy;
    outPhotoLen = jpegLen;
    outPhotoCaption = msg.length() > 1000 ? msg.substring(0, 1000) : msg;  // captions are capped at 1024 chars
  } else if (outCount < OUTBOX_MAX) {
    outbox[outCount++] = msg;
  }
  xSemaphoreGive(outLock);
  if (photoBuf) { free(photoBuf); photoBuf = nullptr; }  // the job is done with the picture
}

// One Bot API call on the shared keep-alive connection. Returns the HTTP status (<= 0 on transport errors).
int call(const char* method, const String& query, const String* body, String& out) {
  if (!client.connected() && !TlsMem::enough()) {  // a new TLS session cannot be built: don't even try
    static uint32_t lastNote = 0;
    if (millis() - lastNote > 60000) {
      lastNote = millis();
      Serial.printf("telegram: not enough internal RAM for TLS (free %u KB, largest block %u KB), waiting\n", (unsigned)TlsMem::freeKb(), (unsigned)TlsMem::largestKb());
      Store::event("telegram: TLS skipped, internal RAM free %u KB, largest block %u KB", (unsigned)TlsMem::freeKb(), (unsigned)TlsMem::largestKb());
    }
    return -100;
  }
  http.begin(client, BASE + "/" + method + query);
  http.setReuse(true);
  http.setConnectTimeout(8000);
  http.setTimeout(8000 + TELEGRAM_POLL_TIMEOUT_S * 1000);
  int code;
  if (body) {
    http.addHeader("Content-Type", "application/json");
    code = http.POST(*body);
  } else {
    code = http.GET();
  }
  if (code > 0) out = http.getString();
  http.end();
  if (code <= 0) {
    client.stop();  // never reuse a connection in an unknown state
    Serial.printf("telegram: %s failed (%d), internal RAM free %u KB, largest block %u KB\n", method, code, (unsigned)TlsMem::freeKb(), (unsigned)TlsMem::largestKb());
  }
  return code;
}

void send(long long chat, const String& text) {
  JsonDocument d;
  d["chat_id"] = chat;
  d["text"] = text.length() > 4000 ? text.substring(0, 4000) : text;  // Telegram caps messages at 4096 chars
  String body, out;
  serializeJson(d, body);
  int code = call("sendMessage", "", &body, out);
  if (code != 200) {
    Serial.printf("telegram: sendMessage failed (HTTP %d)\n", code);
    Store::event("telegram: sendMessage failed (HTTP %d)", code);
  }
}

// sendPhoto as multipart/form-data: the JSON API cannot upload a file.
bool sendPhoto(long long chat, const uint8_t* jpeg, size_t len, const String& caption) {
  const String bnd = "----tars7e3b1f";
  String head = "--" + bnd + "\r\nContent-Disposition: form-data; name=\"chat_id\"\r\n\r\n" + String(chat) + "\r\n--" + bnd +
                "\r\nContent-Disposition: form-data; name=\"caption\"\r\n\r\n" + caption + "\r\n--" + bnd +
                "\r\nContent-Disposition: form-data; name=\"photo\"; filename=\"tars.jpg\"\r\nContent-Type: image/jpeg\r\n\r\n";
  const String tail = "\r\n--" + bnd + "--\r\n";
  const size_t total = head.length() + len + tail.length();
  uint8_t* body = (uint8_t*)ps_malloc(total);
  if (!body) return false;
  memcpy(body, head.c_str(), head.length());
  memcpy(body + head.length(), jpeg, len);
  memcpy(body + head.length() + len, tail.c_str(), tail.length());
  const uint32_t t0 = millis();
  http.begin(client, BASE + "/sendPhoto");
  http.setReuse(true);
  http.setTimeout(15000);
  http.addHeader("Content-Type", "multipart/form-data; boundary=" + bnd);
  int code = http.POST(body, total);
  if (code > 0) http.getString();
  http.end();
  if (code <= 0) client.stop();
  free(body);
  Serial.printf("telegram: sendPhoto %u KB, HTTP %d in %lu ms\n", (unsigned)(len / 1024), code, (unsigned long)(millis() - t0));
  return code == 200;
}

void flushOutbox(long long chat) {
  uint8_t* photo = nullptr;
  size_t photoLen = 0;
  String caption;
  xSemaphoreTake(outLock, portMAX_DELAY);
  photo = outPhoto; photoLen = outPhotoLen; caption = outPhotoCaption;
  outPhoto = nullptr;
  xSemaphoreGive(outLock);
  if (photo) {
    if (!sendPhoto(chat, photo, photoLen, caption)) send(chat, caption);  // the text must arrive even if the picture does not
    free(photo);
  }
  for (;;) {
    String msg;
    xSemaphoreTake(outLock, portMAX_DELAY);
    if (outCount > 0) {
      msg = outbox[0];
      for (int i = 1; i < outCount; i++) outbox[i - 1] = outbox[i];
      outCount--;
    }
    xSemaphoreGive(outLock);
    if (msg.isEmpty()) return;
    send(chat, msg);
  }
}

String statusText() {
  static const char* const SN[] = {"idle", "thinking", "speaking"};
  char buf[260];
  const uint32_t up = millis() / 1000;
  snprintf(buf, sizeof(buf), "State: %s\nWiFi: %d dBm\nChip: %.1f C\nUptime: %luh %lum\nFree heap: %u KB, PSRAM: %u KB\nVolume: %.2f\nMemory: %s", SN[(int)Brain::state()],
           WiFi.RSSI(), temperatureRead(), (unsigned long)(up / 3600), (unsigned long)(up / 60 % 60), ESP.getFreeHeap() / 1024,
           ESP.getFreePsram() / 1024, Audio::volume(),
           Brain::memoryCount() >= 0 ? (String(Brain::memoryCount()) + " fact(s) on the Mac").c_str() : "on the Mac");
  return String(buf) + "\n" + Store::statusLine() + "\n" + Web::statusLine();
}

// Download a file the user sent (PSRAM buffer, caller frees); nullptr on any failure.
uint8_t* download(const char* fileId, size_t& len) {
  String out;
  int c1 = call("getFile", String("?file_id=") + fileId, nullptr, out);
  if (c1 != 200) { Serial.printf("telegram: getFile failed (HTTP %d)\n", c1); return nullptr; }
  JsonDocument d;
  if (deserializeJson(d, out)) return nullptr;
  const char* path = d["result"]["file_path"];
  if (!path) { Serial.println("telegram: getFile returned no path"); return nullptr; }
  http.begin(client, String("https://api.telegram.org/file/bot") + TELEGRAM_BOT_TOKEN + "/" + path);
  http.setReuse(true);
  http.setTimeout(10000);
  const uint32_t t0 = millis();
  int code = http.GET();
  const int n = code == 200 ? http.getSize() : -1;
  uint8_t* buf = (n > 0 && (size_t)n <= PHOTO_MAX_BYTES) ? (uint8_t*)ps_malloc(n) : nullptr;
  size_t got = 0;
  while (buf && got < (size_t)n && millis() - t0 < 20000) {  // read until complete; yields when the link is slow
    int r = http.getStreamPtr()->read(buf + got, n - got);
    if (r > 0) got += r;
  }
  http.end();
  if (!buf || got != (size_t)n) {
    Serial.printf("telegram: download failed (HTTP %d, size %d, got %u)\n", code, n, (unsigned)got);
    Store::event("telegram: photo download failed (HTTP %d, size %d, got %u)", code, n, (unsigned)got);
    client.stop();  // leftover body bytes would corrupt the next request on this connection
    free(buf);
    return nullptr;
  }
  Serial.printf("telegram: downloaded %d KB in %lu ms\n", n / 1024, (unsigned long)(millis() - t0));
  len = n;
  return buf;
}

const char* HELP =
    "Talk to me as you would at the desk. Commands:\n"
    "/say <text> - I speak it out loud at the desk\n"
    "/emo <name> - change my face (/emo list)\n"
    "/volume <0-1> - speaker volume\n"
    "/photo - I take a picture and tell you what I see\n"
    "/memory - what I remember about you\n"
    "/forget <number|all> - make me forget\n"
    "/llm [local|cloud|test] - which brain answers: the Mac (Ollama) or OpenRouter\n"
    "/web [on|off] - web control panel\n"
    "/status - WiFi, memory, uptime, SD card, web\n"
    "Send me a photo (with a caption if you like) and I will tell you what I see.";

// Returns false when the message could not be handled right now and must be retried (brain busy).
bool handle(long long chat, String text) {
  text.trim();
  if (text.isEmpty()) return true;
  robotWake();
  if (!text.startsWith("/")) {
    if (!Brain::askTextRemote(text, onReply)) return false;
    String body, out;
    JsonDocument d;
    d["chat_id"] = chat;
    d["action"] = "typing";
    serializeJson(d, body);
    call("sendChatAction", "", &body, out);
    Serial.printf("telegram: \"%s\"\n", text.c_str());
    Store::convo("telegram message received (%u chars)", (unsigned)text.length());
    return true;
  }
  String cmd = text, arg;
  int sp = text.indexOf(' ');
  if (sp > 0) { cmd = text.substring(0, sp); arg = text.substring(sp + 1); arg.trim(); }
  int at = cmd.indexOf('@');  // "/say@TarsBot" in groups
  if (at > 0) cmd = cmd.substring(0, at);
  cmd.toLowerCase();

  if (cmd == "/start" || cmd == "/help") {
    send(chat, HELP);
  } else if (cmd == "/status") {
    send(chat, statusText());
  } else if (cmd == "/llm") {
    String url;
    Brain::getLocalServer(url);
    arg.toLowerCase();
    if (arg == "local" || arg == "cloud") {
      Brain::setLocal(arg == "local");
    } else if (arg == "test") {
      String msg;
      Brain::probeLocal(msg);
      send(chat, msg);
      return true;
    }
    send(chat, String("Brain: ") + (Brain::local() ? "local (TARS server " + url + ")" : String("cloud (OpenRouter, no long-term memory)")) +
                   "\nUse /llm local, /llm cloud or /llm test.");
  } else if (cmd == "/web") {
    if (arg == "on") { Web::start(); send(chat, "Starting the web server."); }
    else if (arg == "off") { Web::stop(); send(chat, "Stopping the web server."); }
    else send(chat, Web::statusLine() + "\nUse /web on or /web off.");
  } else if (cmd == "/memory") {
    send(chat, Brain::memoryNumbered());
  } else if (cmd == "/forget") {
    if (arg.isEmpty()) { send(chat, "Usage: /forget <number|all>, see /memory"); return true; }
    const int r = Brain::memoryForget(arg);
    send(chat, r > 0 ? (arg == "all" ? "Memory cleared." : "Forgotten.") : r == 0 ? "No such number, see /memory." : "Cannot reach the TARS server on the Mac.");
  } else if (cmd == "/photo") {
    return handle(chat, arg.isEmpty() ? String("Take a picture with your camera and show me what you see.") : arg);
  } else if (cmd == "/say") {
    if (arg.isEmpty()) { send(chat, "Usage: /say <text>"); return true; }
    if (Brain::busy()) return false;
    Brain::say(arg);
    send(chat, "Speaking.");
  } else if (cmd == "/emo") {
    Emotion e;
    if (arg == "list" || arg.isEmpty()) {
      String l = "Emotions:";
      for (uint8_t i = 0; i < static_cast<uint8_t>(Emotion::Count); i++) l += String(" ") + emotionName(static_cast<Emotion>(i));
      send(chat, l);
    } else if (Eyes::parse(arg, e)) {
      Eyes::set(e);
      send(chat, String("Face: ") + emotionName(e));
    } else {
      send(chat, "Unknown emotion. Try /emo list");
    }
  } else if (cmd == "/volume") {
    if (arg.isEmpty()) { send(chat, String("Volume: ") + String(Audio::volume(), 2)); return true; }
    Audio::setVolume(arg.toFloat());
    send(chat, String("Volume: ") + String(Audio::volume(), 2));
  } else {
    send(chat, "Unknown command. /help lists them.");
  }
  return true;
}

bool handlePhoto(long long chat, JsonArray photos, const char* caption) {
  // Largest copy that is at most 800 px wide and small enough to upload quickly; sizes come smallest first.
  const char* id = nullptr;
  int bestW = 0;
  for (JsonObject p : photos) {
    int w = p["width"] | 0;
    size_t bytes = p["file_size"] | 0;
    if (w <= PHOTO_MAX_WIDTH && w >= bestW && (!id || bytes <= PHOTO_PREFER_BYTES)) { bestW = w; id = p["file_id"]; }
  }
  if (!id) { send(chat, "That photo is too large for me."); return true; }
  if (Brain::busy()) return false;
  robotWake();
  size_t len = 0;
  uint8_t* buf = download(id, len);
  if (!buf) { send(chat, "I could not download that photo."); return true; }
  photoBuf = buf;
  if (!Brain::askPhotoRemote(buf, len, String(caption), onReply)) { free(buf); photoBuf = nullptr; return false; }
  Serial.printf("telegram: photo %u KB%s%s\n", (unsigned)(len / 1024), *caption ? " with caption " : "", caption);
  String body, out;
  JsonDocument d;
  d["chat_id"] = chat;
  d["action"] = "typing";
  serializeJson(d, body);
  call("sendChatAction", "", &body, out);
  return true;
}

void pollTask(void*) {
  long long offset = 0;
  uint32_t backoff = 2000;
  // Only plain messages are needed; the filter keeps the parsed document tiny.
  JsonDocument filter;
  filter["result"][0]["update_id"] = true;
  filter["result"][0]["message"]["text"] = true;
  filter["result"][0]["message"]["chat"]["id"] = true;
  filter["result"][0]["message"]["caption"] = true;
  filter["result"][0]["message"]["photo"][0]["file_id"] = true;
  filter["result"][0]["message"]["photo"][0]["width"] = true;
  filter["result"][0]["message"]["photo"][0]["file_size"] = true;

  Serial.println(ALLOWED ? "telegram: ready" : "telegram: setup mode (no TELEGRAM_ALLOWED_CHAT_ID yet)");
  for (;;) {
    if (!Brain::online()) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
    if (ALLOWED) flushOutbox(ALLOWED);

    String q = String("?timeout=") + TELEGRAM_POLL_TIMEOUT_S + "&allowed_updates=%5B%22message%22%5D";
    if (offset) q += String("&offset=") + String((long long)offset);
    String out;
    int code = call("getUpdates", q, nullptr, out);
    if (code != 200) {
      Serial.printf("telegram: getUpdates failed (HTTP %d), retry in %lu ms\n", code, (unsigned long)backoff);
      Store::event("telegram: getUpdates failed (HTTP %d)", code);
      if (code == 401 || code == 404) Serial.println("telegram: token rejected, check TELEGRAM_BOT_TOKEN");
      client.stop();
      vTaskDelay(pdMS_TO_TICKS(backoff));
      backoff = min<uint32_t>(backoff * 2, 30000);
      continue;
    }
    backoff = 2000;

    JsonDocument doc;
    if (deserializeJson(doc, out, DeserializationOption::Filter(filter))) continue;
    bool deferred = false;
    for (JsonObject u : doc["result"].as<JsonArray>()) {
      const long long id = u["update_id"] | 0LL;
      const long long chat = u["message"]["chat"]["id"] | 0LL;
      const char* text = u["message"]["text"] | "";
      if (!ALLOWED) {
        Serial.printf("telegram: message from chat id %lld. Put it in secrets.h as TELEGRAM_ALLOWED_CHAT_ID to enable.\n", chat);
        send(chat, String("Your chat id is ") + String(chat) + ". Add it to secrets.h as TELEGRAM_ALLOWED_CHAT_ID and reflash.");
      } else if (chat != ALLOWED) {
        Serial.printf("telegram: ignored message from unauthorized chat id %lld\n", chat);
      } else if (!u["message"]["photo"].isNull() ? !handlePhoto(chat, u["message"]["photo"], u["message"]["caption"] | "") : !handle(chat, String(text))) {
        deferred = true;  // brain busy: leave it unacknowledged, Telegram keeps it for the next poll
        break;
      }
      offset = id + 1;
    }
    if (deferred) vTaskDelay(pdMS_TO_TICKS(700));
  }
}
}  // namespace

namespace Telegram {
void begin() {
  outLock = xSemaphoreCreateMutex();
  client.setCACertBundle(rootca_crt_bundle_start, rootca_crt_bundle_end - rootca_crt_bundle_start);
  xTaskCreatePinnedToCore(pollTask, "telegram", 12288, nullptr, 1, nullptr, 0);
}

bool notify(const String& text) {
  if (!ALLOWED || !outLock) return false;
  bool queued = false;
  xSemaphoreTake(outLock, portMAX_DELAY);
  if (outCount < OUTBOX_MAX) { outbox[outCount++] = text; queued = true; }
  xSemaphoreGive(outLock);
  return queued;
}
}  // namespace Telegram

#else
namespace Telegram {
void begin() {}
bool notify(const String&) { return false; }
}  // namespace Telegram
#endif
