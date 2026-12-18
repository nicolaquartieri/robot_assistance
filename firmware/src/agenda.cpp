#include "agenda.h"
#include <ArduinoJson.h>
#include <time.h>
#include "brain.h"
#include "storage.h"

namespace Agenda {
namespace {
constexpr const char* FILE_PATH = "/tars/agenda.json";
constexpr int MAX_EVENTS = 10;
constexpr int MORNING_MIN = 6 * 60;                   // the daily refresh happens at the first chance after 06:00 local time
constexpr uint32_t RETRY_MS = 10UL * 60UL * 1000UL;   // while a refresh is due and failing
constexpr uint32_t CHECK_MS = 30UL * 1000UL;
constexpr time_t CLOCK_OK = 1700000000;

struct Event { uint32_t start, end; char title[64]; };
Event events[MAX_EVENTS];
int nEvents = 0;
time_t fetchedAt = 0;        // when the cached list was fetched (epoch), 0 = no list
bool configured = true;
volatile bool forceRefresh = false;
SemaphoreHandle_t lock = nullptr;

long localDay(time_t t) { return (long)((t + (time_t)Store::tzOffsetMin() * 60) / 86400); }
int localMinutes(time_t t) { return (int)(((t + (time_t)Store::tzOffsetMin() * 60) / 60) % 1440); }

Store::Written lastSave;

// Caller holds the lock. Keeps the list on the card, titles included: it is the robot's own storage.
void save() {
  if (!Store::ready()) return;
  JsonDocument d;
  d["fetched"] = (uint32_t)fetchedAt;
  JsonArray a = d["events"].to<JsonArray>();
  for (int i = 0; i < nEvents; i++) {
    JsonObject o = a.add<JsonObject>();
    o["start"] = events[i].start;
    o["end"] = events[i].end;
    o["title"] = events[i].title;
  }
  String out;
  serializeJson(d, out);
  lastSave = Store::replaceTracked(FILE_PATH, out);
}

void load() {
  if (!Store::ready()) return;
  size_t len = 0;
  char* txt = Store::read(FILE_PATH, len);
  if (!txt) return;
  JsonDocument d;
  const DeserializationError err = deserializeJson(d, txt, len);
  free(txt);
  if (err) { Store::event("agenda: agenda.json invalid (%s), ignored", err.c_str()); return; }
  nEvents = 0;
  for (JsonObject e : d["events"].as<JsonArray>()) {
    if (nEvents >= MAX_EVENTS) break;
    Event& ev = events[nEvents++];
    ev.start = e["start"] | 0u;
    ev.end = e["end"] | 0u;
    strlcpy(ev.title, e["title"] | "", sizeof(ev.title));
  }
  fetchedAt = (time_t)(d["fetched"] | 0u);
  Store::event("agenda: %d event(s) restored from the SD card", nEvents);
}

bool refresh() {
  JsonDocument d;
  const int code = Brain::serverGet("/calendar/next?hours=36&limit=10", d, 8000);
  static int lastCode = 200;
  if (code != 200) {
    if (code != lastCode) Store::event("agenda: refresh failed (HTTP %d)", code);  // once per change, not every retry
    lastCode = code;
    return false;
  }
  lastCode = 200;
  if (!(d["configured"] | false)) {
    xSemaphoreTake(lock, portMAX_DELAY);
    configured = false;
    xSemaphoreGive(lock);
    return false;
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  configured = true;
  nEvents = 0;
  for (JsonObject e : d["events"].as<JsonArray>()) {
    if (nEvents >= MAX_EVENTS) break;
    Event& ev = events[nEvents++];
    ev.start = e["start"] | 0u;
    ev.end = e["end"] | 0u;
    strlcpy(ev.title, e["title"] | "", sizeof(ev.title));
  }
  fetchedAt = time(nullptr);
  save();  // every successful fetch replaces the card copy
  const int kept = nEvents;
  xSemaphoreGive(lock);
  const int sent = d["events"].as<JsonArray>().size();
  const bool saved = !Store::ready() || Store::verify(FILE_PATH, lastSave);  // the copy on the card must be what we just kept
  Store::event("agenda: %d event(s) fetched, %d kept%s%s", sent, kept, sent > kept ? " (list is full, the rest is ignored)" : "", saved ? "" : ", NOT saved to the SD card");
  return true;
}

// A refresh is due when nothing is cached, or when the cache is from an earlier day and it is past 06:00 now.
bool due(time_t now) {
  if (forceRefresh) return true;
  if (!fetchedAt) return true;
  return localDay(now) > localDay(fetchedAt) && localMinutes(now) >= MORNING_MIN;
}

void agendaTask(void*) {
  uint32_t lastTry = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(CHECK_MS));
    const time_t now = time(nullptr);
    if (now < CLOCK_OK || !Brain::online()) continue;
    if (!due(now)) continue;
    if (lastTry && !forceRefresh && millis() - lastTry < RETRY_MS) continue;
    lastTry = millis();
    if (refresh()) { forceRefresh = false; lastTry = 0; }
    else forceRefresh = false;  // a manual request is tried once; the normal retry timer continues after that
  }
}

// Caller holds the lock. The first cached event that starts after `now`; -1 if none.
int nextIndex(time_t now) {
  if (!fetchedAt) return -1;
  for (int i = 0; i < nEvents; i++) if ((time_t)events[i].start > now) return i;
  return -1;
}
}  // namespace

void begin() {
  lock = xSemaphoreCreateMutex();
  load();
  xTaskCreatePinnedToCore(agendaTask, "agenda", 6144, nullptr, 1, nullptr, 0);
}

bool next(float& minutes, uint32_t& key) {
  const time_t now = time(nullptr);
  if (now < CLOCK_OK || !lock) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  const int i = nextIndex(now);
  if (i >= 0) { minutes = ((time_t)events[i].start - now) / 60.0f; key = events[i].start; }
  xSemaphoreGive(lock);
  return i >= 0;
}

String nextTitle() {
  const time_t now = time(nullptr);
  if (now < CLOCK_OK || !lock) return "";
  String t;
  xSemaphoreTake(lock, portMAX_DELAY);
  const int i = nextIndex(now);
  if (i >= 0) t = events[i].title;
  xSemaphoreGive(lock);
  return t;
}

void command(const String& args) {
  if (args == "refresh") {
    forceRefresh = true;
    Serial.println("agenda: refreshing from the TARS server within 30 seconds");
    return;
  }
  if (!lock) { Serial.println("agenda: not started"); return; }
  const time_t now = time(nullptr);
  xSemaphoreTake(lock, portMAX_DELAY);
  if (!fetchedAt) Serial.println("agenda: nothing cached yet (needs WiFi, the clock and the TARS server)");
  else Serial.printf("agenda: %d event(s), fetched %ld min ago; next refresh after 06:00 tomorrow%s\n", nEvents, now >= CLOCK_OK ? (long)((now - fetchedAt) / 60) : -1L, Store::ready() ? "; copy on the SD card" : "; no SD card");
  if (!configured) Serial.println("agenda: the server has no calendar set up (see docs/calendar.md)");
  if (now < CLOCK_OK) Serial.println("agenda: the clock is not set yet (no NTP), minutes are unknown");
  const int nx = nextIndex(now);
  for (int i = 0; i < nEvents; i++) {
    const long mins = now >= CLOCK_OK ? ((long)events[i].start - (long)now) / 60 : 0;
    Serial.printf("  %s%s (in %ld min)\n", i == nx ? "> " : "  ", events[i].title, mins);
  }
  xSemaphoreGive(lock);
}
}  // namespace Agenda
