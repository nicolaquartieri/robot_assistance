#pragma once
#include <Arduino.h>

// TARS's non-verbal cues: short synthesized chimes that match each emotion.
enum class Chord : uint8_t {
  Hello, Happy, Question, Sad, Surprised, Thinking, Shutter, Wake,
  Count
};

namespace Audio {
void begin();                              // init I2S + synth task
void play(Chord c);                        // non-blocking; queues behind the current chord
bool parse(const String& name, Chord& out);
const char* name(Chord c);
void toneRequest();                        // 2 s test tone at a fixed audible level
void playPcm(const int16_t* pcm, size_t samples, uint32_t rate);  // mono PCM at any rate; buffer must stay valid until busy() is false
// Streaming variant: start playing while the buffer is still being filled. Call streamAppend() with the
// running total of valid samples and streamEnd() when the data is complete (also on failure).
void streamBegin(const int16_t* pcm, uint32_t rate);
void streamAppend(size_t samplesTotal);
void streamEnd();
bool busy();                               // something is queued or playing
void setVolume(float v);                  // 0.0 .. 1.0 (default is deliberately low)
float volume();
// TARS voice effect on streamed TTS audio. `fx off|on|defaults` or `fx <pitch|hp|lp|ring|ringhz|drive> <value>`.
bool fxCommand(const String& args);
struct FxSettings { bool on; float pitch, hp, lp, ring, ringHz, drive; };
FxSettings fxGet();
void fxSet(const FxSettings& f);               // values are clamped to the same ranges as the console command
void printFx();
}
