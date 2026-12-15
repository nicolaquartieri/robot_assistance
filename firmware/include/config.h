#pragma once

// ---- OLED (SH1106 1.3" I2C) ----
constexpr int PIN_I2C_SDA = 5;  // D4
constexpr int PIN_I2C_SCL = 6;  // D5
constexpr uint8_t OLED_ADDR = 0x3C;
constexpr int OLED_WIDTH = 128;
constexpr int OLED_HEIGHT = 64;
constexpr uint32_t I2C_CLOCK_HZ = 400000;
// ---- BME680 environment sensor (temperature, humidity, pressure, gas) on the same I2C bus as the OLED ----
// Breakout wired for I2C: CS to VCC. SDO to GND gives 0x76, SDO to VCC gives 0x77 (this board answers at 0x77).
constexpr bool BME680_ENABLED = true;  // false = never touch the sensor (use while it is unplugged or to rule it out)
constexpr uint8_t BME680_ADDR = 0x77;
constexpr uint32_t ENV_READ_INTERVAL_MS = 5000;  // one measurement every 5 s; the gas heater makes each one ~200 ms
constexpr float ENV_TEMP_OFFSET_C = 0.0f;        // subtract here if the sensor reads warm (heater / ESP32 self-heating)
constexpr int EYES_FPS = 30;  // lower load on the I2C bus (a full SH1106 refresh is ~25 ms at 400 kHz)

// ---- MAX98357A amp (Phase 2) ----
constexpr int PIN_AMP_BCLK = 4;  // D3
constexpr int PIN_AMP_LRC = 3;   // D2
constexpr int PIN_AMP_DIN = 2;   // D1

// ---- Onboard PDM mic (Phase 3) ----
// Push-to-talk button on D0: held HIGH externally when idle, pulled LOW when pressed.
constexpr int PIN_BUTTON = 1;  // D0
constexpr uint32_t SLEEP_AFTER_MS = 60000;  // idle this long -> sleepy eyes until the next interaction
constexpr uint32_t BUTTON_MIN_HOLD_MS = 300;  // shorter presses are treated as accidental taps

constexpr int PIN_MIC_CLK = 42;
constexpr int PIN_MIC_DATA = 41;

// ---- OpenRouter (Phase 4). Slugs verified against /api/v1/models; both can change at runtime ----
constexpr const char* LLM_MODEL = "google/gemini-3.5-flash-lite";  // audio + image in, tools, JSON schema
// ---- Local brain: the TARS server on the Mac (tars_server.py: Whisper, Ollama, ChromaDB memory, XTTS voice), plain HTTP on the LAN.
// Switchable at runtime; OpenRouter stays the manual fallback ----
constexpr bool LLM_USE_LOCAL = true;                                   // default backend (config.json "brain.backend" overrides)
constexpr const char* LLM_LOCAL_URL = "http://192.168.1.29:8000";  // the TARS server; plain http only
constexpr const char* LOCAL_SESSION = "tars";                      // conversation history the server keeps for this robot
constexpr const char* TTS_MODEL = "google/gemini-3.8-flash-lite-tts";
constexpr const char* TTS_VOICE = "Algenib"; // Charon, Alnilam and Algenib
// TARS voice effect applied on-device to the TTS audio (tunable at runtime with the `fx` console command).
constexpr float FX_PITCH = 0.90f;     // playback speed: below 1 = deeper and slower
constexpr float FX_HP_HZ = 140.0f;    // cut rumble the tiny speaker can't play anyway
constexpr float FX_LP_HZ = 4200.0f;   // cut the top end for a slightly radio-like tone
constexpr float FX_RING_MIX = 0.18f;  // metallic ring modulation, 0 = off
constexpr float FX_RING_HZ = 75.0f;
constexpr float FX_DRIVE = 1.6f;      // soft compression/saturation, 1 = almost clean
constexpr uint32_t TTS_SAMPLE_RATE = 24000;  // Gemini TTS returns 24 kHz 16-bit mono PCM
constexpr uint32_t UPLOAD_SAMPLE_RATE = 8000;  // audio sent to the LLM (mic is 16 kHz, decimated by 2 to halve the upload)
constexpr int LLM_MAX_TOKENS = 200;
constexpr int HISTORY_TURNS = 6;             // user+assistant pairs kept in RAM

// ---- Telegram remote chat ----
constexpr uint32_t TELEGRAM_POLL_TIMEOUT_S = 1;     // getUpdates long-poll length; also bounds the reply latency
constexpr bool TELEGRAM_SHOW_EMOTION = false;        // prefix replies with the face, e.g. "[smug] ..."

// ---- Camera (OV2640) ----
constexpr int CAMERA_JPEG_QUALITY = 12;        // 0-63, lower = better quality and bigger file (VGA ~ 20-40 KB at 12)
constexpr bool CAMERA_VFLIP = true;            // flip these if the picture comes out upside down or mirrored
constexpr bool CAMERA_HMIRROR = false;
constexpr uint32_t CAMERA_IDLE_OFF_MS = 30000; // power the sensor down after this long without a capture

// Wake word (microWakeWord model embedded from models/wake.tflite; values come from the model's JSON manifest).
constexpr float WAKE_CUTOFF = 0.95f;             // average probability over the window needed to trigger
constexpr int WAKE_WINDOW = 5;                   // sliding window length, in model invocations (about 30 ms each)
constexpr size_t WAKE_ARENA_BYTES = 26080;       // tensor arena size from the manifest; grown automatically if too small
constexpr float WAKE_GAIN = 8.0f;                // software gain for the wake path only (the recording path uses a higher one)
constexpr int WAKE_COOLOFF_SLICES = 50;          // ignore this many windows after a detection (~1.5 s)
constexpr int WAKE_RESUME_SLICES = 20;           // and after listening resumes (TARS spoke or a recording ended)
constexpr uint32_t WAKE_RECORD_MS = 8000;        // longest question after the wake word

// ---- SD card (Seeed XIAO ESP32S3 Sense slot) ----
constexpr int PIN_SD_CS = 21;
constexpr int PIN_SD_SCK = 7;   // D8
constexpr int PIN_SD_MISO = 8;  // D9
constexpr int PIN_SD_MOSI = 9;  // D10
constexpr uint32_t SD_FREQ_HZ = 20000000;
constexpr int LOG_MAX_KB = 512;          // log.txt is rotated to log.1.txt beyond this
constexpr int HISTORY_MAX_TURNS = 12;    // upper bound for the history_turns setting

// ---- Web control panel ----
constexpr uint16_t WEB_PORT = 80;
constexpr bool WEB_ENABLED = true;        // default for the "web.enabled" setting; build with -DNO_WEB to leave the module out
constexpr int WEB_TASK_STACK = 8192;      // internal RAM; the control handlers use ArduinoJson
constexpr int WEB_TASK_PRIORITY = 3;      // below audio, mic, eyes and the brain
constexpr uint16_t WEB_STREAM_PORT = 81;  // live video; this server only exists while someone is watching
constexpr int WEB_STREAM_TASK_STACK = 5120;
constexpr uint32_t WEB_STREAM_MAX_S = 600;       // a stream stops by itself after this long
constexpr uint32_t WEB_STREAM_FRAME_MS = 125;    // at most 8 frames per second
constexpr uint32_t WEB_STREAM_BUSY_FRAME_MS = 500;  // 2 per second while TARS is talking to the cloud, so the upload is not starved
constexpr uint32_t WEB_STREAM_IDLE_S = 30;       // started but nobody connected: shut the stream server down

/*
Pin	                            Used by
GPIO1 (D0)	                    Button
GPIO2, 3, 4 (D1, D2, D3)	    Amp DIN, LRC, BCLK
GPIO5, 6 (D4, D5)	            OLED SDA, SCL
GPIO7, 8, 9 (D8, D9, D10)	    SD SCK, MISO, MOSI
GPIO21	                        SD CS, which is also the onboard user LED
GPIO41, 42	                    PDM mic data, clock
GPIO10–18, 38, 39, 40, 47, 48	Camera (fixed by the Sense board)
*/