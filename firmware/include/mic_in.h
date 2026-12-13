#pragma once
#include <Arduino.h>

// Onboard PDM microphone (XIAO ESP32S3 Sense), 16 kHz mono 16-bit.
namespace Mic {
constexpr uint32_t SAMPLE_RATE = 16000;

bool begin();                 // init PDM RX + capture task. Call BEFORE Audio::begin() (PDM needs I2S0)
void setMeter(bool on);       // print a live level bar on the serial console
void setMuted(bool muted);    // half-duplex gate: samples are dropped while TARS speaks
bool muted();
float level();                // smoothed RMS of the last frames, 0.0 .. 1.0

// Push-to-talk: record one utterance. Starts when speech is detected, stops after ~1 s of
// silence or `maxMs`; gives up if nothing is heard within 5 s.
bool startRecording(uint32_t maxMs = 8000);
// Hold-to-talk: records from now until releaseHold() (or the 10 s buffer fills), no speech detection.
bool startHold();
void releaseHold();
bool holding();
bool recording();
// True exactly once when a recording ends. `samples` is 0 if nothing was heard.
bool pollFinished(size_t& samples);
const int16_t* lastRecording(size_t& samples);  // PCM of the last finished recording
}
