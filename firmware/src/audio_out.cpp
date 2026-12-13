#include "audio_out.h"
#include <ESP_I2S.h>
#include <math.h>
#include "config.h"
#include "mic_in.h"

namespace {
constexpr uint32_t SAMPLE_RATE = 24000;  // matches the TTS output rate planned for Phase 4
constexpr uint8_t MAX_VOICES = 4;
constexpr size_t CHUNK = 256;

// One chord: up to 4 simultaneous tones that glide from `freq` to `freq * glide`.
struct Segment {
  float freq[MAX_VOICES];  // 0 = voice unused
  float glide;
  uint16_t ms;
};

// Each cue is a chord of stacked partials with a slow wobble, shaped per emotion.
const Segment HELLO[]     = {{{440, 554, 659, 0}, 1.00f, 220}, {{523, 659, 784, 0}, 1.00f, 220}, {{659, 830, 988, 1319}, 1.00f, 420}};
const Segment HAPPY[]     = {{{523, 659, 784, 0}, 1.12f, 160}, {{659, 784, 988, 0}, 1.12f, 160}, {{784, 988, 1175, 1568}, 1.00f, 320}};
const Segment QUESTION[]  = {{{392, 494, 587, 0}, 1.00f, 200}, {{392, 494, 587, 0}, 1.60f, 450}};
const Segment SAD[]       = {{{440, 523, 659, 0}, 0.85f, 350}, {{330, 392, 494, 0}, 0.80f, 600}};
const Segment SURPRISED[] = {{{880, 1109, 1319, 0}, 1.25f, 140}, {{1319, 1568, 1976, 0}, 1.00f, 260}};
const Segment THINKING[]  = {{{330, 415, 0, 0}, 1.06f, 260}, {{349, 440, 0, 0}, 1.06f, 260}, {{370, 466, 0, 0}, 1.06f, 260}};

const Segment SHUTTER[]   = {{{3000, 1500, 0, 0}, 0.60f, 30}, {{1800, 900, 0, 0}, 0.60f, 50}};

const Segment WAKE[]      = {{{988, 0, 0, 0}, 1.00f, 70}, {{1319, 1976, 0, 0}, 1.00f, 110}};  // short "yes?" blip

struct Phrase { const Segment* seg; uint8_t n; };
#define PHRASE(a) {a, sizeof(a) / sizeof(a[0])}
const Phrase PHRASES[] = {PHRASE(HELLO), PHRASE(HAPPY), PHRASE(QUESTION),
                          PHRASE(SAD), PHRASE(SURPRISED), PHRASE(THINKING), PHRASE(SHUTTER), PHRASE(WAKE)};

const char* const NAMES[] = {"hello", "happy", "question", "sad", "surprised", "thinking", "shutter", "wake"};

I2SClass i2s;
QueueHandle_t queue;
volatile float vol = 0.15f;

uint32_t shortWrites = 0;

// The amp picks left, right or (L+R)/2 from the voltage on its SD pin; with SD unconnected that
// level varies by board. Sending the same sample on both slots plays regardless of that choice.
void writeChunk(const int16_t* buf, size_t n) {
  int16_t st[CHUNK * 2];
  for (size_t k = 0; k < n; k++) st[2 * k] = st[2 * k + 1] = buf[k];
  size_t want = n * 2 * sizeof(int16_t);
  if (i2s.write((const uint8_t*)st, want) != want) shortWrites++;
}

void render(const Phrase& p) {
  int16_t buf[CHUNK];
  const uint32_t t0 = millis();
  shortWrites = 0;
  float phase[MAX_VOICES] = {0};
  float wobble = 0;

  for (uint8_t s = 0; s < p.n; s++) {
    const Segment& seg = p.seg[s];
    const uint32_t total = (uint32_t)seg.ms * SAMPLE_RATE / 1000;
    uint8_t voices = 0;
    for (float f : seg.freq) voices += f > 0;
    if (!voices) continue;

    uint32_t i = 0;
    while (i < total) {
      size_t n = min<uint32_t>(CHUNK, total - i);
      for (size_t k = 0; k < n; k++, i++) {
        float t = (float)i / total;
        float glide = 1.0f + (seg.glide - 1.0f) * t;
        // 5 ms attack/release per segment avoids clicks; the end of a chord decays softly
        float env = fminf(1.0f, fminf(i, total - i) / (0.005f * SAMPLE_RATE));
        wobble += 2.0f * M_PI * 5.5f / SAMPLE_RATE;
        float vib = 1.0f + 0.006f * sinf(wobble);
        float sum = 0;
        for (uint8_t v = 0; v < MAX_VOICES; v++) {
          if (seg.freq[v] <= 0) continue;
          phase[v] += 2.0f * M_PI * seg.freq[v] * glide * vib / SAMPLE_RATE;
          if (phase[v] > 2.0f * M_PI) phase[v] -= 2.0f * M_PI;
          // fundamental plus a quiet octave gives a slightly reedy synthetic timbre
          sum += sinf(phase[v]) + 0.25f * sinf(2.0f * phase[v]);
        }
        buf[k] = (int16_t)(sum / (voices * 1.25f) * env * vol * 32767.0f);
      }
      writeChunk(buf, n);
    }
  }
  // flush silence so the DMA buffers end on zero, not on the last tone
  memset(buf, 0, sizeof(buf));
  for (int k = 0; k < 4; k++) writeChunk(buf, CHUNK);
  Serial.printf("chord rendered in %lu ms, short writes: %lu, volume %.2f\n",
                (unsigned long)(millis() - t0), (unsigned long)shortWrites, vol);
}

constexpr uint8_t CMD_TONE = 201;
constexpr uint8_t CMD_PLAYBACK = 202;

// 2 s of 440 Hz sine at a fixed, clearly audible level (ignores the volume setting).
void testTone() {
  int16_t buf[CHUNK];
  float ph = 0;
  for (uint32_t i = 0; i < 2 * SAMPLE_RATE; i += CHUNK) {
    for (size_t k = 0; k < CHUNK; k++) {
      ph += 2.0f * M_PI * 440.0f / SAMPLE_RATE;
      if (ph > 2.0f * M_PI) ph -= 2.0f * M_PI;
      buf[k] = (int16_t)(sinf(ph) * 0.4f * 32767.0f);
    }
    writeChunk(buf, CHUNK);
  }
  memset(buf, 0, sizeof(buf));
  for (int k = 0; k < 4; k++) writeChunk(buf, CHUNK);
  Serial.printf("tone done, short writes: %lu\n", (unsigned long)shortWrites);
}

const int16_t* pcmData = nullptr;
uint32_t pcmRate = 16000;
volatile size_t pcmAvail = 0;   // samples of pcmData that are valid so far (grows while a download streams in)
volatile bool pcmDone = true;   // no more samples will arrive
volatile uint8_t pending = 0;  // queued + playing jobs

// Plays mono PCM at `pcmRate` through the 24 kHz output (linear resample). The buffer may still be
// filling: playback follows pcmAvail and waits if it catches up, until pcmDone.
struct Fx {
  bool on = true;
  float pitch = FX_PITCH, hp = FX_HP_HZ, lp = FX_LP_HZ, ring = FX_RING_MIX, ringHz = FX_RING_HZ, drive = FX_DRIVE;
} fx;
volatile bool pcmFx = false;  // TTS audio gets the voice effect, mic playback does not

float onePole(float hz) { return 1.0f - expf(-2.0f * (float)M_PI * hz / SAMPLE_RATE); }

void playPcm() {
  int16_t buf[CHUNK];
  const bool useFx = pcmFx && fx.on;
  const float step = (float)pcmRate / SAMPLE_RATE * (useFx ? fx.pitch : 1.0f);
  const float aHp = onePole(fx.hp), aLp = onePole(fx.lp);
  const float norm = 1.0f / tanhf(fx.drive);
  float hpState = 0, lpState = 0, ringPhase = 0;
  const float ringInc = 2.0f * (float)M_PI * fx.ringHz / SAMPLE_RATE;
  const float scale = fminf(1.0f, vol * 3.0f);
  shortWrites = 0;
  size_t j = 0;
  uint32_t lastProgress = millis();
  for (;;) {
    const bool done = pcmDone;  // read before pcmAvail: once done, pcmAvail is final
    const size_t avail = pcmAvail;
    const size_t outAvail = done ? (size_t)(avail / step) : (avail > 1 ? (size_t)((avail - 1) / step) : 0);
    if (j >= outAvail) {
      if (done || millis() - lastProgress > 15000) break;
      vTaskDelay(pdMS_TO_TICKS(5));
      continue;
    }
    lastProgress = millis();
    const size_t n = min(CHUNK, outAvail - j);
    for (size_t k = 0; k < n; k++, j++) {
      float pos = j * step;
      size_t i = (size_t)pos;
      float frac = pos - i;
      float a = pcmData[i], b = pcmData[min(i + 1, avail - 1)];
      float x = a + (b - a) * frac;
      if (useFx) {
        x /= 32768.0f;
        hpState += aHp * (x - hpState);
        x -= hpState;                                    // high-pass
        lpState += aLp * (x - lpState);
        x = lpState;                                     // low-pass
        x *= 1.0f - fx.ring + fx.ring * sinf(ringPhase);  // ring mod: metallic edge
        ringPhase += ringInc;
        if (ringPhase > 2.0f * (float)M_PI) ringPhase -= 2.0f * (float)M_PI;
        x = tanhf(fx.drive * x) * norm * 32768.0f;       // soft clip evens out the level
      }
      buf[k] = (int16_t)(x * scale);
    }
    writeChunk(buf, n);
  }
  memset(buf, 0, sizeof(buf));
  for (int k = 0; k < 4; k++) writeChunk(buf, CHUNK);
  Serial.printf("playback done, short writes: %lu\n", (unsigned long)shortWrites);
}

bool startI2S(int bclk, int lrc, int din) {
  i2s.setPins(bclk, lrc, din);
  return i2s.begin(I2S_MODE_STD, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO,
                   I2S_STD_SLOT_BOTH);
}

void send(uint8_t id) {
  if (!queue) return;
  pending = pending + 1;
  if (xQueueSend(queue, &id, 0) != pdTRUE) pending = pending - 1;
}

void synthTask(void*) {
  uint8_t id;
  for (;;) {
    if (xQueueReceive(queue, &id, portMAX_DELAY) != pdTRUE) continue;
    Mic::setMuted(true);  // half-duplex: don't let the mic hear TARS's own voice
    if (id == CMD_TONE) { shortWrites = 0; testTone(); }
    else if (id == CMD_PLAYBACK) playPcm();
    else render(PHRASES[id]);
    vTaskDelay(pdMS_TO_TICKS(150));  // let the speaker's tail die out before listening again
    Mic::setMuted(false);
    if (pending) pending = pending - 1;
  }
}
}  // namespace

namespace Audio {
void begin() {
  if (!startI2S(PIN_AMP_BCLK, PIN_AMP_LRC, PIN_AMP_DIN)) {
    Serial.println("I2S init failed: check amp wiring pins in config.h");
    return;
  }
  queue = xQueueCreate(4, sizeof(uint8_t));
  xTaskCreatePinnedToCore(synthTask, "audio", 6144, nullptr, 2, nullptr, 0);
  Serial.printf("Audio ready (volume %.2f)\n", vol);
}

void play(Chord c) { send(static_cast<uint8_t>(c)); }

void toneRequest() { send(CMD_TONE); }

void playPcm(const int16_t* pcm, size_t samples, uint32_t rate) {
  if (!queue || !pcm || !samples) return;
  pcmData = pcm;
  pcmAvail = samples;
  pcmDone = true;
  pcmRate = rate;
  pcmFx = false;
  send(CMD_PLAYBACK);
}

void streamBegin(const int16_t* pcm, uint32_t rate) {
  if (!queue || !pcm) return;
  pcmData = pcm;
  pcmAvail = 0;
  pcmDone = false;
  pcmRate = rate;
  pcmFx = true;
  send(CMD_PLAYBACK);
}

void streamAppend(size_t samplesTotal) { pcmAvail = samplesTotal; }
void streamEnd() { pcmDone = true; }

bool busy() { return pending > 0; }

bool parse(const String& n, Chord& out) {
  for (uint8_t i = 0; i < static_cast<uint8_t>(Chord::Count); i++) {
    if (n.equalsIgnoreCase(NAMES[i])) {
      out = static_cast<Chord>(i);
      return true;
    }
  }
  return false;
}

const char* name(Chord c) { return NAMES[static_cast<uint8_t>(c)]; }

void setVolume(float v) { vol = constrain(v, 0.0f, 1.0f); }
float volume() { return vol; }

void printFx() {
  Serial.printf("fx %s: pitch %.2f hp %.0f Hz lp %.0f Hz ring %.2f @ %.0f Hz drive %.2f\n", fx.on ? "on" : "off", fx.pitch, fx.hp, fx.lp,
                fx.ring, fx.ringHz, fx.drive);
}

FxSettings fxGet() { return {fx.on, fx.pitch, fx.hp, fx.lp, fx.ring, fx.ringHz, fx.drive}; }

void fxSet(const FxSettings& f) {
  fx.on = f.on;
  fx.pitch = constrain(f.pitch, 0.6f, 1.3f);
  fx.hp = constrain(f.hp, 20.0f, 1000.0f);
  fx.lp = constrain(f.lp, 1000.0f, 11000.0f);
  fx.ring = constrain(f.ring, 0.0f, 1.0f);
  fx.ringHz = constrain(f.ringHz, 10.0f, 500.0f);
  fx.drive = constrain(f.drive, 0.5f, 6.0f);
}

bool fxCommand(const String& args) {
  String a = args;
  a.trim();
  if (a == "on" || a == "off") { fx.on = a == "on"; }
  else if (a == "defaults") { fx = Fx(); }
  else if (a.isEmpty()) { /* just print */ }
  else {
    const int sp = a.indexOf(' ');
    if (sp < 0) return false;
    const String k = a.substring(0, sp);
    const float v = a.substring(sp + 1).toFloat();
    if (k == "pitch") fx.pitch = constrain(v, 0.6f, 1.3f);
    else if (k == "hp") fx.hp = constrain(v, 20.0f, 1000.0f);
    else if (k == "lp") fx.lp = constrain(v, 1000.0f, 11000.0f);
    else if (k == "ring") fx.ring = constrain(v, 0.0f, 1.0f);
    else if (k == "ringhz") fx.ringHz = constrain(v, 10.0f, 500.0f);
    else if (k == "drive") fx.drive = constrain(v, 0.5f, 6.0f);
    else return false;
  }
  printFx();
  return true;
}
}  // namespace Audio
