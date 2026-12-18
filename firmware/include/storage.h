#pragma once
#include <Arduino.h>

// microSD storage. Everything that writes is asynchronous (queue + low-priority task), so no other task ever waits for the
// card. Without a card every call is a harmless no-op and TARS runs on its compiled defaults.
namespace Store {
bool begin();                                              // mount the card; false = no usable card
bool ready();
char* read(const char* path, size_t& len);                 // blocking; PSRAM buffer (caller frees), null-terminated, nullptr if missing
bool replace(const char* path, const char* data, size_t len);  // atomic replace, queued; false = it could not even be queued
bool replace(const char* path, const String& s);
// Self-check for writes. replace() only queues: success there says nothing about the card. A feature that tells the user
// "saved" keeps what it queued and then verifies it: the file on the card must have the same length and checksum.
struct Written { bool queued = false; size_t len = 0; uint32_t sum = 0; };
Written replaceTracked(const char* path, const char* data, size_t len);
Written replaceTracked(const char* path, const String& s);
bool verify(const char* path, const Written& w);           // waits for the writer, reads the file back, compares; logs "verify: ..."
bool replaceVerified(const char* path, const char* data, size_t len);  // replaceTracked + verify, for callers that hold no lock
void remove(const char* path);                             // queued
void event(const char* fmt, ...) __attribute__((format(printf, 1, 2)));  // timestamped log line
void convo(const char* fmt, ...) __attribute__((format(printf, 1, 2)));  // same, but only when conversation logging is on
void setConversationLog(bool on);
bool conversationLog();
void setLogMaxKb(int kb);
int logMaxKb();
void setTzOffsetMin(int minutes);
int tzOffsetMin();
void tick();                                               // from loop(): NTP start, periodic stats line
void tail(size_t bytes);                                   // print the end of log.txt to Serial
void flush(uint32_t timeoutMs);                            // wait until queued writes are on the card
String tailString(size_t bytes);                           // the end of log.txt as text ("" when empty)
using ListFn = void (*)(const char* name, size_t size, void* ctx);
int list(const char* dir, ListFn cb, void* ctx);           // plain files in a directory (temp files hidden); returns the count
void timestampName(char* out, size_t n);                   // "20261031_143005", or "up<seconds>" until NTP has the time
String statusLine();                                       // one line for /status and the `sd` command
void printStatus();
const char* resetReason();
}
