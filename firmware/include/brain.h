#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include "emotion.h"

// Brain: audio/text/picture in -> LLM (TARS persona) -> emotion + reply -> TTS -> speaker. Cloud = OpenRouter, local = the TARS server.
namespace Brain {
bool begin();                                    // connect WiFi + start the worker task
enum class State : uint8_t { Idle, Thinking, Speaking };
State state();
void tick();                                     // call from loop(): WiFi reconnect with backoff, offline/online feedback
bool online();
bool busy();                                     // a request is in flight or still being spoken
void prewarm();                                  // start the TLS connection early (e.g. when the button is pressed)
void askText(const String& text);                // non-blocking
// Remote chat (Telegram): same brain, but nothing is spoken or chimed. The reply (or an error message,
// ok=false) goes to the callback, which runs on the brain task, so it must only hand the text over.
// jpeg/jpegLen is the picture TARS took for this answer (nullptr otherwise); it is only valid during the call.
using ReplyFn = void (*)(const String& text, Emotion emotion, bool ok, const uint8_t* jpeg, size_t jpegLen);
bool askTextRemote(const String& text, ReplyFn onReply);  // false = busy/offline, try again later
// A picture sent by the user; the buffer must stay valid until onReply has been called.
bool askPhotoRemote(const uint8_t* jpeg, size_t len, const String& caption, ReplyFn onReply);
void askAudio(const int16_t* pcm, size_t samples);  // 16 kHz mono; buffer must stay valid while busy()
void say(const String& text);                    // speak text directly (TTS only)
// Same, for alerts: false = could not start (busy, offline); `onFail` runs on the brain task if the speech then fails (ok=false, text = what to say).
bool sayNotify(const String& text, ReplyFn onFail);
void setTts(const String& model, uint32_t rate, const String& voice = ""); // switch TTS model at runtime
void getTts(String& model, uint32_t& rate, String& voice);
// Which brain answers: the TARS server on the Mac (Whisper, Ollama, ChromaDB memory, cloned voice) or OpenRouter.
void setLocal(bool on);
bool local();
bool setLocalServer(const String& url);          // http://host[:port] of tars_server.py; false = rejected
void getLocalServer(String& url);
int serverGet(const char* path, JsonDocument& out, uint32_t timeoutMs = 5000);  // authenticated GET on the TARS server; HTTP code, <= 0 = unreachable
bool probeLocal(String& message);                // blocking check of the TARS server (about 4 s at worst)
// Long-term memory lives on the Mac only (works in cloud mode too, as long as the server is reachable).
int memoryCount();                               // last known number of facts, -1 = unknown
bool memoryList(String& joined, int& count);     // facts joined with '\n', oldest first; false = server unreachable
String memoryNumbered();                         // "1. fact\n2. ..." or a short message, for the console and Telegram
int memoryForget(const String& which);           // a number (1-based) or "all": 1 done, 0 no such number, -1 unreachable
void setHistoryTurns(int n);                     // turns of conversation kept (1..HISTORY_MAX_TURNS)
int historyTurns();
void clearHistory();
// The most recent answer (spoken or silent), for the web page. `seq` increases with every new one.
struct Exchange { uint32_t seq; String heard, text; Emotion emotion; bool ok; };
Exchange lastExchange();
void printStatus();
}
