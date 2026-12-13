# TARS: ESP32-S3 AI Robot Assistant, Implementation Plan (v2)

Hardware: Seeed XIAO ESP32S3 Sense (8MB PSRAM, PDM mic, OV2640 camera), SH1106 1.3" I2C OLED, MAX98357A I2S amp, 4Ω 3W speaker. USB powered.

Decisions locked in:
1. **No backend server.** The ESP32-S3 does everything it can locally and talks **directly to OpenRouter** over HTTPS for everything else.
2. **TTS via an OpenRouter TTS model** (Gemini Flash TTS family).
3. **On-device wake word** from day one, no push-to-talk.
4. **Persona: TARS** (the robot from *Interstellar*), English only. (Originally TARS from *Project Hail Mary*; switched after Phase 5.)
5. **USB power only.**
6. **Camera vision on the ESP32** so TARS can see and discuss the world around it.

## 1. What runs where

| Capability | Where | How |
|---|---|---|
| Wake word ("Hey TARS") | **ESP32** | ESP-SR WakeNet first, then a custom model (see Phase 3) |
| Audio front end (noise suppression, AGC, VAD) | **ESP32** | ESP-SR AFE, with software gain on the PDM mic |
| Simple offline commands (stop, volume up/down, sleep, mute) | **ESP32** | ESP-SR MultiNet (English) |
| Eyes and emotions | **ESP32** | Custom Adafruit_GFX eye renderer (`eyes_render.h`) |
| Chime sounds (greetings, emotions, thinking) | **ESP32** | Synthesised on-device (sums of sine waves, no cloud) |
| Camera capture, resize, JPEG encode | **ESP32** | `esp_camera`, QVGA/VGA JPEG |
| Motion / presence detection (proactive attention) | **ESP32** | Frame differencing now, optional ESP-DL person detection later |
| Speech understanding (STT) + personality + vision reasoning | **OpenRouter LLM** | One multimodal chat call: `input_audio` + optional `image_url` |
| Speech output (TTS) | **OpenRouter TTS model** | `/api/v1/audio/speech`, 24 kHz 16-bit mono PCM |

The robot sends **one** multimodal request per turn. The audio clip goes in as `input_audio`, so there is no separate STT service. The system prompt gives TARS his personality, and a `look()` tool lets the model ask for a photo.

## 2. Verified OpenRouter facts, and what is still open

- **Audio input:** the chat completions endpoint accepts base64 `input_audio` with a format (wav/mp3/pcm16/...). Only models whose input modalities include audio work. Filter the Models page to find them.
- **TTS:** OpenRouter has a dedicated OpenAI-style speech endpoint, `POST /api/v1/audio/speech`, returning raw audio bytes. The Gemini TTS model listed is **`google/gemini-3.1-flash-tts-preview`**, with 24 kHz 16-bit mono PCM output.
- **"Gemini 3.8 Flash Lite TTS" did not show up in my search.** Treat the model as a config string and confirm the exact slug and price in the Models list before Phase 4. The Gemini TTS family accepts style instructions in the text, which we use for TARS's voice.
- **Open:** the single model that takes audio and images and calls tools. It should be a fast multimodal model, for example a Gemini Flash-class model on OpenRouter. Confirm its modalities and tool support, and keep it swappable. A `models` fallback list is supported.
- **Open:** whether chat-completions audio *output* (`modalities: ["text","audio"]`, streaming only) is good enough to skip the separate TTS call. Try it as an experiment, and keep the TTS endpoint as the default.

## 3. Pin map (unchanged)

| Function | XIAO pin | GPIO | Notes |
|---|---|---|---|
| OLED SDA / SCL | D4 / D5 | 5 / 6 | I2C 0x3C, run the bus at 400 kHz or higher |
| Amp BCLK / LRC / DIN | D1 / D2 / D3 | 2 / 3 / 4 | I2S1, standard mode |
| Amp VIN / GND | 5V / GND | | Add a 100–470µF cap near the amp |
| Mic CLK / DATA | onboard | 42 / 41 | PDM, I2S0 |
| Camera | onboard | various | OV2640. No overlap with the pins above. |

Leave D8–D10 free (SD slot).

## 4. Software stack

- PlatformIO, `espressif32`, Arduino-ESP32 3.x, board `seeed_xiao_esp32s3`, OPI PSRAM enabled.
- Libraries: `Adafruit SH110X` + `Adafruit GFX`, `ESP_I2S`, `esp_camera`, `ESP_SR`, `ArduinoJson`, `WiFiClientSecure`.
- Use the **ESP root CA bundle** for TLS (no `setInsecure()`). Keep a **keep-alive** HTTPS connection to `openrouter.ai` and pre-warm it when the wake word fires. A cold TLS handshake costs 1–2 s on this chip.
- Check that the Arduino core's mbedTLS can allocate in PSRAM. If internal RAM runs out during TLS plus audio, switch to ESP-IDF with Arduino as a component.
- Secrets (WiFi, OpenRouter key) go in NVS or a git-ignored `secrets.h`.
- **Key safety:** the key lives on the device. Create a dedicated OpenRouter key with a low **credit limit**, and rotate it if the device is lost.
- Task layout: core 0 handles WiFi/TLS/HTTP, core 1 handles audio front end and wake word. Eyes run as a low-priority task, with I2C and display updates kept off the audio path.

## 5. Phases (each ends with a testable demo)

### Phase 0: Setup
PlatformIO project (`firmware/`, `docs/`), `secrets.example.h`, serial logging, PSRAM check.
**Done when:** serial prints 8MB PSRAM and WiFi connects.

### Phase 1: Eyes (feature 3)
- `eyes::Renderer<Adafruit_SH1106G>` (the display is an SH1106; check the 2-pixel column offset).
- `EyesController` with emotions: NEUTRAL, HAPPY, SAD, ANGRY, CURIOUS, CONFUSED, THINKING, SLEEPY, SURPRISED, LISTENING.
- TARS has no face in the film; the OLED eyes are a deliberate addition. Keep them minimal and deadpan.
- **Done when:** a serial command (`emo happy`) switches expressions and eyes animate smoothly.

### Phase 2: Speaker and chime sounds (feature 4)
- I2S1 standard-mode playback, 24 kHz mono to match the TTS output. Use a PSRAM ring buffer, software volume, and a soft ramp to avoid pops.
- On-device **chord synthesiser**: 3–4 sine partials with an envelope. Examples: rising major chord for happy, falling minor chord for sad, repeated chord for "amaze amaze amaze", a short chord for wake acknowledgment.
- **Done when:** the robot plays chords and a pre-baked WAV cleanly while the eyes animate.

### Phase 3: Microphone and wake word (feature 2)
- PDM mic on I2S0 at 16 kHz. Run the ESP-SR AFE (noise suppression, AGC, VAD).
- **Wake word:** start with a stock WakeNet model to validate the pipeline. Then build a custom **"Hey TARS"** model. Two routes to evaluate:
  1. A microWakeWord-style small TFLite-Micro model, trained on synthetic voices, which is known to run on the S3.
  2. Espressif's custom wake word service.
- After the wake word, record until the VAD detects end of speech, with a max of about 8 s. Store the clip in PSRAM as 16 kHz 16-bit WAV (about 32 KB/s).
- MultiNet local commands: "stop", "volume up", "volume down", "mute", "go to sleep". They work offline and cost no tokens.
- **Done when:** saying "Hey TARS" makes the eyes react and the chord plays. A clip is captured and can be dumped for inspection.

### Phase 4: Cloud brain direct from the ESP32 (feature 1)
- **4a Text smoke test:** send a hard-coded text prompt to `chat/completions` with the TARS system prompt. Print the reply.
- **4b Audio in:** send the recorded clip as `input_audio` (base64, wav) in the same call. The reply is JSON: `{"emotion": "<enum>", "text": "..."}`. Use `response_format` json_schema if the model supports it, otherwise a leading `[emotion]` tag.
- **4c TTS:** call `/api/v1/audio/speech` with the Gemini TTS model and PCM output. Prefix the text with a style instruction (see section 6) and stream the bytes straight into the playback buffer.
- **Latency plan:** stream the LLM response (SSE), split at the first sentence boundary, and start TTS on sentence 1 while sentence 2 is generated. TARS speaks in short sentences, so this works well. Play a thinking chord and the echolocation animation while waiting.
- Cap `max_tokens`, keep short rolling history in RAM (last 4–6 turns), and log token usage.
- **Done when:** you say "Hey TARS, what is two plus two?" and TARS answers aloud in character.

### Phase 5: Integration and state machine
`IDLE → WAKE → LISTENING → THINKING → (LOOKING) → SPEAKING → IDLE`, plus `OFFLINE` and `ERROR`.

| State | Eyes | Audio |
|---|---|---|
| IDLE | Blinks, wandering, sleepy after N minutes | Wake word + motion watch |
| LISTENING | Wide/attentive | Capturing |
| THINKING | Thinking look + echolocation | Idle |
| LOOKING | Echolocation pulse | Camera capture |
| SPEAKING | Emotion from LLM | Playing, mic gated |
| OFFLINE/ERROR | Confused/sad plus short on-screen text | Local commands only |

- Half-duplex: the mic is gated while speaking so TARS does not hear himself. Barge-in via software AEC is a later upgrade.
- WiFi and TLS reconnect with backoff, request timeouts, and an in-character apology chord plus line on failure.
- **Done when:** the full wake → listen → think → speak → emote loop works repeatedly without a reboot.

### Phase 6: Vision (feature 6) — implemented, untested on the device
Implemented as: a `look` boolean in the reply JSON instead of a tool call; the firmware takes a VGA JPEG (`camera.cpp`), shows scanning eyes + shutter click, and re-asks with the image. Photos sent to the Telegram bot are described too. Serial: `snap`, `look [question]`, `res [vga|svga|xga|sxga|uxga]`. Telegram: `/photo`, photos in and out. The picture orientation (`CAMERA_VFLIP`/`CAMERA_HMIRROR` in `config.h`), resolution and JPEG quality are runtime settings saved in `config.json`; the web panel adds snapshot, live video and saving full-resolution photos to `/tars/photos/`.
- OV2640 at QVGA/VGA, JPEG quality about 12, frame buffer in PSRAM. Target 10–30 KB per image to keep tokens and latency low.
- **Pull model (default):** declare a `look` tool to the LLM. When the user says "what do you see?" or asks about an object, the model calls `look`. The firmware captures a frame, plays the echolocation animation, and sends a follow-up request with the image as a base64 `image_url` data URI.
- **Same-turn option:** attach a fresh frame with the audio when the clip contains certain trigger words, to save a round trip. Decide after measuring latency.
- **Proactive attention (on-device, free):** frame differencing detects motion or presence, the eyes glance toward it, and TARS may greet. Rate-limit this strictly (for example once per 10 minutes) so it does not spend tokens or get annoying. Optional later: ESP-DL human/face detection.
- Respect privacy: images are sent only when the user asks or after a visible proactive cue. Add a mute or camera-off command.
- **Done when:** "Hey TARS, what is this?" while holding an object gets a correct, in-character description.

### Phase 3b: Wake word runtime — implemented, untested on the device
- microWakeWord streaming model on TFLite Micro (bundled with the Arduino core) plus the microfrontend library vendored in `firmware/lib/`; task on core 1, fed from the mic task, button push-to-talk unchanged. Details and training steps in `docs/wake-word.md`.
- Installed model is the custom "Hey TARS" (trained in Colab, working on the device). Still to do: a long false-accept test and the final cutoff in `config.h`; tune live with `wake cutoff` or the web panel.

### Phase 8: SD card — implemented, untested on the device
- Settings, persona, remembered facts, conversation history and a rolling log on a FAT32 microSD card; async writes, optional card. See `docs/sd-card.md`.

### Phase 9: Web control panel — implemented, untested in a browser
Arduino `WebServer` on port 80 (REST API + page files from `/tars/web/` on the SD card), a second server on port 81 only while someone watches live video (MJPEG, up to 8 fps). Controls emotions, chimes, say/ask, volume, voice FX, wake word, TTS, persona, memory, log, camera snapshot/resolution/orientation, photo gallery on the card. No password yet (LAN only); every write needs the `X-TARS` header. Stop and start with `web off` / `web on` (console) or `/web off|on` (Telegram). Camera resolution (`res`) and photo saving came with it, and the System tab shows the chip temperature (also in the log and Telegram `/status`). Page files are copied to the card from the repo's `web/` folder. Next: a password for the panel. See `docs/web.md`.

### Phase 10: Local brain on the Mac, robot-defined agent — implemented, being tested on the device
`tars_server.py` (copy in `server/`) runs Whisper, a stock `gemma4:12b` through Ollama, ChromaDB memory and XTTS-v2 in the cloned voice. The robot owns the agent: persona (`persona.h`, SD `persona.txt`), the hardware tools (`firmware/src/agent.cpp`: take_photo, save_photo, set_volume, set_voice_effect, set_wake_word) and a sensor snapshot are sent with each request, so there is no custom Ollama model. A turn is at most two WiFi requests: `POST /agent` (the model decides; memory lookups stay on the Mac) and, only when hardware was used, `POST /agent/confirm` with the results; memory is written only after a confirmed action. Voice is a separate audio download (`/ask {"say"}`). A shared token (`TARS_SERVER_TOKEN` in `secrets.h`, `TARS_TOKEN` on the server) protects the robot endpoints. OpenRouter stays as a manual fallback (`llm cloud`, web System tab): no tools and no long-term memory there. See `docs/local-brain.md` and `docs/tars_api_endpoints.md`.

### Phase 7: Polish
- Barge-in (AEC using the playback buffer as reference), "stop" interrupt.
- WiFi provisioning (captive portal or BLE), OTA updates. (The config page is done: Phase 9.) Password for the web panel.
- Persistent facts in NVS/LittleFS (for example the user's name).
- Better wake-word accuracy tuning, a false-accept test over a day, and a threshold tuned per room.
- Enclosure: sealed speaker chamber, mic away from the speaker, camera window, OLED bezel, thermal check (WiFi + camera + amp).

## 6. TARS persona (system prompt design)

TARS is the Marine Corps robot from *Interstellar*: calm, deadpan, precise, with dry understated wit and adjustable "settings" (humor 75 percent, honesty 90 percent in the film). The prompt in `firmware/include/persona.h` captures these traits. Check the details against the film, since I wrote them from memory:

- **Speech style:** short, clear sentences; contractions are fine; military-engineer vocabulary; a straight answer first and a joke second; never excited.
- **Settings gag:** humor starts at 75 percent and honesty at 90 percent; the user can ask for a change ("humor setting 50 percent") and the tone follows it through the rolling history.
- **Address:** the user is "Cooper" (the film's pilot). Change it in `persona.h` if you prefer another name.
- **Behavior rules in the prompt:** stay in character; at most 1-2 short sentences per reply; always return an emotion tag (mostly neutral); admit when it does not know; say numbers in words so TTS reads them cleanly; for vision, report what it sees like a status readout (shapes, materials, count).
- **Voice via TTS:** the `instructions` field asks for a deadpan, low, even delivery. Voice names are Gemini voices such as Charon (see `TTS_VOICE` in `config.h`).
- **Emotion mapping:** the LLM's `emotion` field drives both the eyes and the chime (happy → rising major chord, sad → falling minor, curious → open fifth).
- Keep the persona prompt in one file (`firmware/include/persona.h`) so it can be tuned quickly.

## 7. Risks

| Risk | Mitigation |
|---|---|
| Custom "Hey TARS" wake word is hard to train well | Start with a stock wake word, then use microWakeWord or Espressif's service. Budget extra time and test false accepts. |
| TLS plus audio buffers exhaust internal RAM | Keep-alive connection, PSRAM for large buffers, ESP-IDF fallback |
| End-to-end latency (record → LLM → TTS → play) | Short clips, streaming, sentence-level TTS, pre-warmed TLS, thinking animation and chord |
| API key on the device | Credit-limited dedicated key, secrets in NVS, optional tiny proxy later (not planned) |
| Token cost from audio and images | Small JPEGs, cap clip length, short replies, cheap fast model, strict proactive rate limit |
| Model and slug uncertainty (TTS, multimodal) | Everything configurable, verify in the Models list in Phase 4 |
| Speaker self-hearing | Half-duplex gating first, AEC later |
| Always-on mic and camera privacy | Visible status on the OLED, mute command, images only on request |
| SH1106 offset glitches | Verify the column offset at bring-up |

## 8. Order of work
Phase 0 → 1 → 2 → 3 (each piece verified alone) → 4a → 4b → 4c → 5 → 6 → 7.
Phases 1, 2 and the stock-wake-word part of 3 are independent and can proceed in parallel. Start the custom wake-word training early since it has the longest lead time.

## 9. Open questions
1. Exact TTS and multimodal model slugs (confirm in the OpenRouter Models list).
2. Should TARS also speak unprompted (greetings when someone appears), or only respond to the wake word?
