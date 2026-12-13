#include "wakeword.h"
#include <freertos/stream_buffer.h>
#include <esp_heap_caps.h>
#include <tensorflow/lite/micro/micro_interpreter.h>
#include <tensorflow/lite/micro/micro_mutable_op_resolver.h>
#include <tensorflow/lite/micro/micro_allocator.h>
#include <tensorflow/lite/micro/micro_resource_variable.h>
#include <tensorflow/lite/schema/schema_generated.h>
#include <frontend.h>
#include <frontend_util.h>
#include "config.h"

// The model is linked in from models/wake.tflite (board_build.embed_files in platformio.ini).
extern const uint8_t modelStart[] asm("_binary_models_wake_tflite_start");
extern const uint8_t modelEnd[] asm("_binary_models_wake_tflite_end");

namespace {
// The audio frontend must match the settings the model was trained with (same for every microWakeWord model).
constexpr int FEATURES = 40;
constexpr int SLICE_MS = 30;
constexpr int STEP_MS = 10;
constexpr size_t VAR_ARENA_BYTES = 1024;
constexpr size_t MAX_WINDOW = 16;

StreamBufferHandle_t sb = nullptr;
TaskHandle_t task = nullptr;
volatile bool detectedFlag = false;
volatile bool resetReq = false;
volatile bool heldFlag = true;
volatile bool enabledFlag = true;
volatile bool debugFlag = false;
volatile float gain = WAKE_GAIN;
volatile uint8_t cutoff8 = (uint8_t)(WAKE_CUTOFF * 255.0f);
volatile int windowSize = WAKE_WINDOW;

// Stats for `wake status`.
volatile uint32_t detections = 0, invokes = 0, droppedSamples = 0, invokeUsSum = 0, invokeUsMax = 0;
volatile uint8_t maxAvg = 0;

tflite::MicroMutableOpResolver<20> resolver;
tflite::MicroInterpreter* interp = nullptr;
tflite::MicroAllocator* varAlloc = nullptr;
tflite::MicroResourceVariables* vars = nullptr;
uint8_t* varArena = nullptr;
uint8_t* tensorArena = nullptr;
size_t arenaBytes = 0;
struct FrontendState fe;

uint8_t probs[MAX_WINDOW];
int probIdx = 0;
int ignoreWindows = -WAKE_RESUME_SLICES;
int strideStep = 0;

bool registerOps() {
  return resolver.AddCallOnce() == kTfLiteOk && resolver.AddVarHandle() == kTfLiteOk && resolver.AddReshape() == kTfLiteOk &&
         resolver.AddReadVariable() == kTfLiteOk && resolver.AddStridedSlice() == kTfLiteOk && resolver.AddConcatenation() == kTfLiteOk &&
         resolver.AddAssignVariable() == kTfLiteOk && resolver.AddConv2D() == kTfLiteOk && resolver.AddMul() == kTfLiteOk &&
         resolver.AddAdd() == kTfLiteOk && resolver.AddMean() == kTfLiteOk && resolver.AddFullyConnected() == kTfLiteOk &&
         resolver.AddLogistic() == kTfLiteOk && resolver.AddQuantize() == kTfLiteOk && resolver.AddDepthwiseConv2D() == kTfLiteOk &&
         resolver.AddAveragePool2D() == kTfLiteOk && resolver.AddMaxPool2D() == kTfLiteOk && resolver.AddPad() == kTfLiteOk &&
         resolver.AddPack() == kTfLiteOk && resolver.AddSplitV() == kTfLiteOk;
}

// Internal RAM is scarce: the two TLS sessions (brain, Telegram) need most of it, so big buffers go to PSRAM.
uint8_t* allocBig(size_t n) {
  uint8_t* p = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return p ? p : (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

StaticStreamBuffer_t sbStruct;

void newVarState() {
  varAlloc = tflite::MicroAllocator::Create(varArena, VAR_ARENA_BYTES);
  vars = tflite::MicroResourceVariables::Create(varAlloc, 20);
}

bool loadModel() {
  const tflite::Model* model = tflite::GetModel(modelStart);
  if (model->version() != TFLITE_SCHEMA_VERSION) { Serial.println("wake: model schema not supported"); return false; }
  if (!registerOps()) { Serial.println("wake: could not register ops"); return false; }
  varArena = (uint8_t*)heap_caps_malloc(VAR_ARENA_BYTES, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  // The manifest size is too small for the esp-nn build we link (TFLM logs "Failed to resize buffer" when it is), so start at 1.5x, then 2x.
  const size_t tries[] = {WAKE_ARENA_BYTES * 3 / 2, WAKE_ARENA_BYTES * 2};
  tensorArena = allocBig(tries[1] + 16);
  if (!varArena || !tensorArena) { Serial.println("wake: out of memory for the arenas"); return false; }
  for (size_t t : tries) {
    newVarState();
    interp = new tflite::MicroInterpreter(model, resolver, tensorArena, (t + 15) & ~15u, vars);
    if (interp->AllocateTensors() == kTfLiteOk) { arenaBytes = (t + 15) & ~15u; break; }
    delete interp;
    interp = nullptr;
  }
  if (!interp) { Serial.println("wake: AllocateTensors failed (arena too small?)"); return false; }
  TfLiteTensor* in = interp->input(0);
  TfLiteTensor* out = interp->output(0);
  if (in->dims->size != 3 || in->dims->data[0] != 1 || in->dims->data[2] != FEATURES || in->type != kTfLiteInt8 || out->type != kTfLiteUInt8) {
    Serial.println("wake: model input/output is not a microWakeWord streaming model");
    return false;
  }
  Serial.printf("wake: model %u KB, arena %u B (used %u), stride %d, cutoff %.2f window %d, %s RAM\n",
                (unsigned)(modelEnd - modelStart) / 1024, (unsigned)arenaBytes, (unsigned)interp->arena_used_bytes(), in->dims->data[1],
                WAKE_CUTOFF, WAKE_WINDOW, esp_ptr_internal(tensorArena) ? "internal" : "PSRAM");
  return true;
}

bool setupFrontend() {
  FrontendConfig c;
  c.window.size_ms = SLICE_MS;
  c.window.step_size_ms = STEP_MS;
  c.filterbank.num_channels = FEATURES;
  c.filterbank.lower_band_limit = 125.0f;
  c.filterbank.upper_band_limit = 7500.0f;
  c.noise_reduction.smoothing_bits = 10;
  c.noise_reduction.even_smoothing = 0.025f;
  c.noise_reduction.odd_smoothing = 0.06f;
  c.noise_reduction.min_signal_remaining = 0.05f;
  c.pcan_gain_control.enable_pcan = 1;
  c.pcan_gain_control.strength = 0.95f;
  c.pcan_gain_control.offset = 80.0f;
  c.pcan_gain_control.gain_bits = 21;
  c.log_scale.enable_log = 1;
  c.log_scale.scale_shift = 6;
  return FrontendPopulateState(&c, &fe, 16000);
}

void clearProbs(int ignore) {
  memset(probs, 0, sizeof(probs));
  ignoreWindows = -ignore;
}

// One 30 ms feature block in, maybe a detection out. Mirrors ESPHome's streaming model logic.
void runModel(const int8_t* feat) {
  TfLiteTensor* in = interp->input(0);
  const int stride = in->dims->data[1];
  strideStep %= stride;
  memcpy(tflite::GetTensorData<int8_t>(in) + FEATURES * strideStep, feat, FEATURES);
  if (++strideStep < stride) return;

  const uint32_t t0 = micros();
  if (interp->Invoke() != kTfLiteOk) { Serial.println("wake: invoke failed"); return; }
  const uint32_t us = micros() - t0;
  invokeUsSum += us;
  if (us > invokeUsMax) invokeUsMax = us;
  invokes++;

  const int win = constrain((int)windowSize, 1, (int)MAX_WINDOW);
  const uint8_t p = interp->output(0)->data.uint8[0];
  probIdx = (probIdx + 1) % win;
  probs[probIdx] = p;
  const uint8_t cut = cutoff8;
  if (p < cut && ignoreWindows < 0) ignoreWindows++;  // cool-off: windows below the cutoff count towards re-arming

  uint32_t sum = 0;
  for (int i = 0; i < win; i++) sum += probs[i];
  const uint8_t avg = sum / win;
  if (avg > maxAvg) maxAvg = avg;
  if (debugFlag && (p > 20 || avg > 20)) Serial.printf("wake: p=%3u avg=%3u cut=%u%s\n", p, avg, cut, ignoreWindows < 0 ? " (cooling)" : "");
  if (ignoreWindows >= 0 && sum > (uint32_t)cut * win) {
    detections++;
    detectedFlag = true;
    clearProbs(WAKE_COOLOFF_SLICES);
  }
}

void wakeTask(void*) {
  int16_t buf[320];  // 20 ms
  for (;;) {
    if (resetReq) {  // listening resumed after a gap: stale audio and model state must not leak into the next utterance
      resetReq = false;
      while (xStreamBufferReceive(sb, buf, sizeof(buf), 0)) {}
      FrontendReset(&fe);
      strideStep = 0;
      probIdx = 0;
      clearProbs(WAKE_RESUME_SLICES);
    }
    size_t got = xStreamBufferReceive(sb, buf, sizeof(buf), pdMS_TO_TICKS(40));
    if (!got) continue;
    const int16_t* p = buf;
    size_t left = got / sizeof(int16_t);
    while (left) {
      size_t used = 0;
      FrontendOutput out = FrontendProcessSamples(&fe, p, left, &used);
      p += used;
      left -= used;
      if (!out.size) continue;
      int8_t feat[FEATURES];
      for (size_t i = 0; i < out.size && i < FEATURES; i++) {
        // Same scaling as ESPHome: input = (feature * 256) / (25.6 * 26.0) - 128, to match the int8 training features.
        int32_t v = ((int32_t)out.values[i] * 256 + 333) / 666 - 128;
        feat[i] = (int8_t)constrain(v, -128, 127);
      }
      if (enabledFlag) runModel(feat);
    }
  }
}
}  // namespace

namespace Wake {
bool begin() {
  if (modelEnd - modelStart < 1024) return false;
  if (!setupFrontend()) { Serial.println("wake: audio frontend init failed"); return false; }
  if (!loadModel()) return false;
  const size_t sbBytes = 16000 * sizeof(int16_t) / 2;  // 0.5 s of slack between the mic task and this one
  uint8_t* sbStore = allocBig(sbBytes + 1);
  if (!sbStore) return false;
  sb = xStreamBufferCreateStatic(sbBytes, 1, sbStore, &sbStruct);
  if (!sb) return false;
  clearProbs(WAKE_RESUME_SLICES);
  xTaskCreatePinnedToCore(wakeTask, "wake", 8192, nullptr, 2, &task, 1);  // floating point: stays on one core
  Serial.printf("wake: listening (internal heap free %u KB, largest block %u KB)\n", (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
                (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
  return true;
}

void feed(const int16_t* raw, size_t n) {
  if (!sb || !enabledFlag) return;
  if (heldFlag) { heldFlag = false; resetReq = true; }
  int16_t tmp[320];
  const float g = gain;
  size_t k = min(n, (size_t)320);
  for (size_t i = 0; i < k; i++) tmp[i] = (int16_t)constrain(raw[i] * g, -32768.0f, 32767.0f);
  if (xStreamBufferSend(sb, tmp, k * sizeof(int16_t), 0) != k * sizeof(int16_t)) droppedSamples += k;
}

void hold() { heldFlag = true; }
bool pollDetected() {
  if (!detectedFlag) return false;
  detectedFlag = false;
  return true;
}
void setEnabled(bool on) { enabledFlag = on; if (on) heldFlag = true; }
bool enabled() { return enabledFlag && sb; }
void setCutoff(float p) { cutoff8 = (uint8_t)(constrain(p, 0.05f, 1.0f) * 255.0f); }
void setWindow(int n) { windowSize = constrain(n, 1, (int)MAX_WINDOW); }
void setGain(float g) { gain = constrain(g, 0.5f, 60.0f); }
float getCutoff() { return cutoff8 / 255.0f; }
int getWindow() { return windowSize; }
float getGain() { return gain; }
void setDebug(bool on) { debugFlag = on; }

int bestAvg() { return maxAvg; }
uint32_t detectionCount() { return detections; }

void printStatus() {
  if (!sb) { Serial.println("wake: not running (no usable model)"); return; }
  const uint32_t n = invokes;
  Serial.printf("wake: %s | cutoff %.2f window %d gain %.1f | detections %lu | invokes %lu (avg %lu us, max %lu us) | best avg since last status %u/255 | dropped %lu | stack free %u B | internal heap free %u KB, largest block %u KB\n",
                enabledFlag ? "on" : "off", cutoff8 / 255.0f, (int)windowSize, (float)gain, (unsigned long)detections, (unsigned long)n,
                n ? (unsigned long)(invokeUsSum / n) : 0UL, (unsigned long)invokeUsMax, (unsigned)maxAvg, (unsigned long)droppedSamples,
                (unsigned)uxTaskGetStackHighWaterMark(task),
                (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024), (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
  maxAvg = 0;
}
}  // namespace Wake
