#include "mic_in.h"
#include <ESP_I2S.h>
#include <math.h>
#include "config.h"
#include "wakeword.h"

namespace {
constexpr size_t FRAME = 320;                       // 20 ms at 16 kHz
constexpr float GAIN = 18.0f;                       // the PDM mic is quiet; boost in software (clipped)
constexpr size_t REC_MAX_SAMPLES = 16000 * 10;      // 10 s buffer in PSRAM
constexpr size_t PREROLL_FRAMES = 3;                // keep 60 ms before speech so word starts aren't cut
constexpr uint32_t END_SILENCE_MS = 1000;
constexpr uint32_t NO_SPEECH_MS = 5000;

enum class Rec : uint8_t { Idle, Waiting, Capturing, Done, Empty };

I2SClass i2s;
volatile bool meterOn = false;
volatile bool mutedFlag = false;
volatile float smoothed = 0;

int16_t* recBuf = nullptr;
volatile size_t recLen = 0;
size_t lastLen = 0;
volatile Rec recState = Rec::Idle;
volatile bool holdMode = false;  // recording is controlled by the button, not by silence detection
uint32_t recMaxMs = 0, recStartMs = 0, lastVoiceMs = 0;
float noiseFloor = 0.01f;

void micTask(void*) {
  int16_t buf[FRAME];
  uint32_t lastPrint = 0;
  for (;;) {
    size_t got = i2s.readBytes((char*)buf, sizeof(buf));
    size_t n = got / sizeof(int16_t);
    if (!n) continue;

    // The wake word listens only while nothing else uses the mic: not while TARS speaks or a recording runs.
    if (mutedFlag || recState != Rec::Idle) Wake::hold();
    else Wake::feed(buf, n);

    if (mutedFlag) {
      smoothed = 0;
      continue;
    }

    double acc = 0;
    for (size_t i = 0; i < n; i++) {
      float s = constrain(buf[i] * GAIN, -32768.0f, 32767.0f);
      buf[i] = (int16_t)s;
      acc += (double)s * s;
    }
    float rms = sqrtf(acc / n) / 32768.0f;
    smoothed = 0.8f * smoothed + 0.2f * rms;

    Rec st = recState;
    uint32_t now = millis();
    if (st == Rec::Idle || st == Rec::Done || st == Rec::Empty) {
      noiseFloor = 0.98f * noiseFloor + 0.02f * rms;  // track the room while not recording
    } else {
      bool voice = rms > noiseFloor * 3.0f + 0.006f;
      if (holdMode) {  // Capturing; ends when the button is released (releaseHold) or the buffer is full
        size_t take = min(n, REC_MAX_SAMPLES - recLen);
        memcpy(recBuf + recLen, buf, take * sizeof(int16_t));
        recLen = recLen + take;
        if (take < n) recState = Rec::Done;
      } else if (st == Rec::Waiting) {
        if (recLen + n > PREROLL_FRAMES * FRAME) {  // slide the pre-roll window
          memmove(recBuf, recBuf + n, (recLen - n) * sizeof(int16_t));
          recLen = recLen - n;
        }
        memcpy(recBuf + recLen, buf, n * sizeof(int16_t));
        recLen = recLen + n;
        if (voice) {
          lastVoiceMs = now;
          recState = Rec::Capturing;
        } else if (now - recStartMs > NO_SPEECH_MS) {
          recLen = 0;
          recState = Rec::Empty;
        }
      } else {  // Capturing
        size_t take = min(n, REC_MAX_SAMPLES - recLen);
        memcpy(recBuf + recLen, buf, take * sizeof(int16_t));
        recLen = recLen + take;
        if (voice) lastVoiceMs = now;
        if (take < n || now - lastVoiceMs > END_SILENCE_MS || now - recStartMs > recMaxMs)
          recState = Rec::Done;
      }
    }

    if (meterOn && now - lastPrint > 100) {
      lastPrint = now;
      char bar[41];
      int len = constrain((int)(smoothed * 80), 0, 40);  // full bar at ~50% of full scale
      memset(bar, '#', len);
      memset(bar + len, ' ', 40 - len);
      bar[40] = 0;
      Serial.printf("mic |%s| %.3f (floor %.3f)\n", bar, smoothed, noiseFloor);
    }
  }
}
}  // namespace

namespace Mic {
bool begin() {
  recBuf = (int16_t*)ps_malloc(REC_MAX_SAMPLES * sizeof(int16_t));
  if (!recBuf) {
    Serial.println("Mic: PSRAM allocation failed");
    return false;
  }
  i2s.setPinsPdmRx(PIN_MIC_CLK, PIN_MIC_DATA);
  if (!i2s.begin(I2S_MODE_PDM_RX, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO)) {
    Serial.println("Mic init failed");
    return false;
  }
  xTaskCreatePinnedToCore(micTask, "mic", 4096, nullptr, 3, nullptr, 0);
  Serial.println("Mic ready (16 kHz PDM)");
  return true;
}

void setMeter(bool on) { meterOn = on; }
void setMuted(bool m) { mutedFlag = m; }
bool muted() { return mutedFlag; }
float level() { return smoothed; }

bool startRecording(uint32_t maxMs) {
  if (!recBuf || recording()) return false;
  holdMode = false;
  recLen = 0;
  recMaxMs = maxMs;
  recStartMs = lastVoiceMs = millis();
  recState = Rec::Waiting;
  return true;
}

bool startHold() {
  if (!recBuf || recording()) return false;
  recLen = 0;
  holdMode = true;
  recState = Rec::Capturing;
  return true;
}

bool holding() { return holdMode; }

void releaseHold() {
  if (!holdMode) return;
  holdMode = false;
  if (recState == Rec::Capturing) recState = Rec::Done;
}

bool recording() { return recState == Rec::Waiting || recState == Rec::Capturing; }

bool pollFinished(size_t& samples) {
  Rec st = recState;
  if (st != Rec::Done && st != Rec::Empty) return false;
  lastLen = st == Rec::Done ? recLen : 0;
  samples = lastLen;
  recState = Rec::Idle;
  return true;
}

const int16_t* lastRecording(size_t& samples) {
  samples = lastLen;
  return recBuf;
}
}  // namespace Mic
