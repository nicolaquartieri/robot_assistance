#include "storage.h"
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <stdarg.h>
#include <time.h>
#include "config.h"

namespace {
constexpr const char* DIR = "/tars";
constexpr const char* LOG = "/tars/log.txt";
constexpr const char* LOG_OLD = "/tars/log.1.txt";
constexpr int QUEUE_LEN = 16;

struct Op {
  enum Type : uint8_t { Replace, Append, Remove } type;
  char* path;  // heap copy, freed by the writer
  char* data;  // PSRAM copy, freed by the writer
  size_t len;
};

bool mounted = false;
QueueHandle_t queue = nullptr;
SemaphoreHandle_t fsLock = nullptr;
TaskHandle_t writerTask = nullptr;
volatile bool convoOn = true;
volatile int maxKb = LOG_MAX_KB;
volatile int tzMin = 0;
volatile uint32_t dropped = 0, writeErrors = 0, logged = 0;
bool ntpStarted = false;

char* dupPath(const char* p) {
  char* d = (char*)malloc(strlen(p) + 1);
  if (d) strcpy(d, p);
  return d;
}

bool enqueue(Op::Type t, const char* path, const char* data, size_t len) {
  if (!mounted) return false;
  Op op{t, dupPath(path), nullptr, len};
  if (data && len) {
    op.data = (char*)ps_malloc(len);
    if (op.data) memcpy(op.data, data, len);
    else { free(op.path); dropped++; return false; }
  }
  if (!op.path || xQueueSend(queue, &op, 0) != pdTRUE) {
    free(op.path);
    free(op.data);
    dropped++;
    return false;
  }
  return true;
}

void rotateIfNeeded() {
  File f = SD.open(LOG, FILE_READ);
  if (!f) return;
  const size_t size = f.size();
  f.close();
  if (size < (size_t)maxKb * 1024) return;
  SD.remove(LOG_OLD);
  SD.rename(LOG, LOG_OLD);
}

void doReplace(const Op& op) {
  String tmp = String(op.path) + ".tmp";
  File f = SD.open(tmp, FILE_WRITE);
  if (!f) { writeErrors++; return; }
  const bool ok = f.write((const uint8_t*)op.data, op.len) == op.len;
  f.close();
  if (!ok) { writeErrors++; SD.remove(tmp); return; }
  SD.remove(op.path);  // FAT cannot rename over an existing file
  if (!SD.rename(tmp, op.path)) writeErrors++;
}

void writer(void*) {
  Op op;
  for (;;) {
    if (xQueueReceive(queue, &op, portMAX_DELAY) != pdTRUE) continue;
    xSemaphoreTake(fsLock, portMAX_DELAY);
    if (op.type == Op::Replace) {
      doReplace(op);
    } else if (op.type == Op::Remove) {
      SD.remove(op.path);
    } else {
      File f = SD.open(op.path, FILE_APPEND);
      if (!f) { writeErrors++; }
      else {
        if (f.write((const uint8_t*)op.data, op.len) != op.len) writeErrors++;
        f.close();
        rotateIfNeeded();
      }
    }
    xSemaphoreGive(fsLock);
    free(op.path);
    free(op.data);
  }
}

void stamp(char* out, size_t n) {
  const time_t now = time(nullptr);
  if (now > 1700000000) {
    struct tm t;
    const time_t local = now + (time_t)tzMin * 60;
    gmtime_r(&local, &t);
    strftime(out, n, "%Y-%m-%d %H:%M:%S", &t);
  } else {
    snprintf(out, n, "+%lus", (unsigned long)(millis() / 1000));
  }
}

void vlog(const char* fmt, va_list ap) {
  if (!mounted) return;
  char body[400];
  vsnprintf(body, sizeof(body), fmt, ap);
  for (char* c = body; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';  // one event per line
  char line[460], ts[24];
  stamp(ts, sizeof(ts));
  const int n = snprintf(line, sizeof(line), "%s %s\n", ts, body);
  if (n > 0 && enqueue(Op::Append, LOG, line, min((size_t)n, sizeof(line) - 1))) logged++;
}
}  // namespace

namespace Store {
const char* resetReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_SW: return "software reset";
    case ESP_RST_PANIC: return "crash (panic)";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "other watchdog";
    case ESP_RST_BROWNOUT: return "brown-out";
    case ESP_RST_DEEPSLEEP: return "deep sleep wake";
    case ESP_RST_EXT: return "external reset";
    default: return "unknown";
  }
}

bool begin() {
  fsLock = xSemaphoreCreateMutex();
  queue = xQueueCreate(QUEUE_LEN, sizeof(Op));
  SPI.begin(PIN_SD_SCK, PIN_SD_MISO, PIN_SD_MOSI, PIN_SD_CS);
  if (!SD.begin(PIN_SD_CS, SPI, SD_FREQ_HZ) || SD.cardType() == CARD_NONE) {
    Serial.println("SD: no usable card (insert a FAT32 card; running on compiled defaults)");
    return false;
  }
  if (!SD.exists(DIR)) SD.mkdir(DIR);
  if (!SD.exists("/tars/photos")) SD.mkdir("/tars/photos");
  if (!SD.exists("/tars/web")) SD.mkdir("/tars/web");
  mounted = true;
  xTaskCreatePinnedToCore(writer, "sdwrite", 5120, nullptr, 1, &writerTask, 0);
  static const char* const TYPES[] = {"none", "MMC", "SD", "SDHC", "unknown"};
  Serial.printf("SD: %s card, %llu MB, %llu MB free\n", TYPES[min((int)SD.cardType(), 4)], SD.cardSize() / (1024 * 1024),
                (SD.totalBytes() - SD.usedBytes()) / (1024 * 1024));
  return true;
}

bool ready() { return mounted; }

char* read(const char* path, size_t& len) {
  len = 0;
  if (!mounted) return nullptr;
  xSemaphoreTake(fsLock, portMAX_DELAY);
  const String tmp = String(path) + ".tmp";
  if (!SD.exists(path) && SD.exists(tmp)) SD.rename(tmp, path);  // a write was interrupted after the old file was removed
  char* buf = nullptr;
  File f = SD.open(path, FILE_READ);
  if (f && !f.isDirectory()) {
    const size_t size = f.size();
    buf = (char*)ps_malloc(size + 1);
    if (buf) {
      len = f.read((uint8_t*)buf, size);
      buf[len] = 0;
    }
  }
  if (f) f.close();
  xSemaphoreGive(fsLock);
  return buf;
}

bool replace(const char* path, const char* data, size_t len) { return enqueue(Op::Replace, path, data, len); }
bool replace(const char* path, const String& s) { return enqueue(Op::Replace, path, s.c_str(), s.length()); }

static uint32_t checksum(const char* d, size_t n) {  // FNV-1a: enough to tell two file contents apart
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < n; i++) { h ^= (uint8_t)d[i]; h *= 16777619u; }
  return h;
}

Written replaceTracked(const char* path, const char* data, size_t len) {
  Written w;
  w.len = len;
  w.sum = checksum(data, len);
  w.queued = enqueue(Op::Replace, path, data, len);
  return w;
}
Written replaceTracked(const char* path, const String& s) { return replaceTracked(path, s.c_str(), s.length()); }

bool verify(const char* path, const Written& w) {
  if (!mounted) return false;
  if (!w.queued) { event("verify: %s NOT QUEUED (write queue full or out of memory)", path); return false; }
  bool ok = false;
  size_t got = 0;
  for (int attempt = 0; attempt < 3 && !ok; attempt++) {  // the writer may still be busy with older operations
    flush(1500);
    char* b = read(path, got);
    ok = b && got == w.len && checksum(b, got) == w.sum;
    free(b);
    if (!ok) delay(300);
  }
  if (ok) event("verify: %s on the card, %u bytes match", path, (unsigned)w.len);
  else event("verify: %s MISMATCH (expected %u bytes, card has %u)", path, (unsigned)w.len, (unsigned)got);
  return ok;
}

bool replaceVerified(const char* path, const char* data, size_t len) { return verify(path, replaceTracked(path, data, len)); }
void remove(const char* path) { enqueue(Op::Remove, path, nullptr, 0); }

void event(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vlog(fmt, ap);
  va_end(ap);
}

void convo(const char* fmt, ...) {
  if (!convoOn) return;
  va_list ap;
  va_start(ap, fmt);
  vlog(fmt, ap);
  va_end(ap);
}

void setConversationLog(bool on) { convoOn = on; }
bool conversationLog() { return convoOn; }
void setLogMaxKb(int kb) { maxKb = constrain(kb, 32, 8192); }
int logMaxKb() { return maxKb; }
void setTzOffsetMin(int m) { tzMin = constrain(m, -720, 840); }
int tzOffsetMin() { return tzMin; }

void tick() {
  static uint32_t lastStats = 0;
  if (!ntpStarted && WiFi.status() == WL_CONNECTED) {
    ntpStarted = true;
    configTime(0, 0, "pool.ntp.org", "time.google.com");  // the offset is applied when formatting, so the log stays in UTC internally
  }
  if (mounted && millis() - lastStats > 300000) {
    lastStats = millis();
    event("stats: internal heap %u KB free (low %u KB, largest block %u KB), PSRAM %u KB free, WiFi %d dBm, chip %.1f C, queue drops %lu, write errors %lu",
          (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024), (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
          (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024), (unsigned)(ESP.getFreePsram() / 1024),
          WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0, temperatureRead(), (unsigned long)dropped, (unsigned long)writeErrors);
  }
}

void tail(size_t bytes) {
  if (!mounted) { Serial.println("SD: not available"); return; }
  xSemaphoreTake(fsLock, portMAX_DELAY);
  File f = SD.open(LOG, FILE_READ);
  if (!f) { xSemaphoreGive(fsLock); Serial.println("log: empty"); return; }
  const size_t size = f.size();
  if (size > bytes) {
    f.seek(size - bytes);
    f.readStringUntil('\n');  // drop the partial first line
  }
  while (f.available()) Serial.write(f.read());
  f.close();
  xSemaphoreGive(fsLock);
}

void flush(uint32_t timeoutMs) {
  if (!mounted) return;
  for (uint32_t t = millis(); uxQueueMessagesWaiting(queue) && millis() - t < timeoutMs;) delay(10);
  xSemaphoreTake(fsLock, portMAX_DELAY);  // an operation that was already taken from the queue holds this until it is done
  xSemaphoreGive(fsLock);
}

String tailString(size_t bytes) {
  if (!mounted) return "SD: not available";
  xSemaphoreTake(fsLock, portMAX_DELAY);
  File f = SD.open(LOG, FILE_READ);
  String out;
  if (f) {
    const size_t size = f.size();
    if (size > bytes) {
      f.seek(size - bytes);
      f.readStringUntil('\n');
    }
    out.reserve(min(size, bytes) + 1);
    while (f.available()) out += (char)f.read();
    f.close();
  }
  xSemaphoreGive(fsLock);
  return out;
}

int list(const char* dir, ListFn cb, void* ctx) {
  if (!mounted) return 0;
  int n = 0;
  xSemaphoreTake(fsLock, portMAX_DELAY);
  File d = SD.open(dir);
  if (d && d.isDirectory()) {
    for (File f = d.openNextFile(); f; f = d.openNextFile()) {
      const String name = f.name();
      if (!f.isDirectory() && !name.endsWith(".tmp")) { cb(name.c_str(), f.size(), ctx); n++; }
      f.close();
    }
  }
  if (d) d.close();
  xSemaphoreGive(fsLock);
  return n;
}

void timestampName(char* out, size_t n) {
  const time_t now = time(nullptr);
  if (now > 1700000000) {
    struct tm t;
    const time_t local = now + (time_t)tzMin * 60;
    gmtime_r(&local, &t);
    strftime(out, n, "%Y%m%d_%H%M%S", &t);
  } else {
    snprintf(out, n, "up%lu", (unsigned long)(millis() / 1000));
  }
}

String statusLine() {
  if (!mounted) return "SD: no card";
  char buf[120];
  snprintf(buf, sizeof(buf), "SD: %llu MB free of %llu MB, log %lu lines", (SD.totalBytes() - SD.usedBytes()) / (1024 * 1024),
           SD.totalBytes() / (1024 * 1024), (unsigned long)logged);
  return String(buf);
}

void printStatus() {
  Serial.println(statusLine());
  if (!mounted) return;
  Serial.printf("sd: conversations in log %s, log max %d KB, utc offset %d min, queue drops %lu, write errors %lu, writer stack free %u B\n",
                convoOn ? "on" : "off", (int)maxKb, (int)tzMin, (unsigned long)dropped, (unsigned long)writeErrors,
                (unsigned)uxTaskGetStackHighWaterMark(writerTask));
}
}  // namespace Store
