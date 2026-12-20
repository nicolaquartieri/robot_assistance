# TARS desk robot

![image info](TARS.jpg)

A small desk robot with the personality of TARS from *Interstellar*, running on a Seeed XIAO ESP32-S3 Sense. It has animated OLED eyes, answers to the wake word "Hey TARS", sees through its camera, talks through a speaker and can be controlled from Telegram or a web page it serves itself.

The thinking can happen in two places, and you switch between them at any time:

- **Local brain (default):** a small server on your own computer (`server/tars_server.py`) runs the language model with Ollama, speech recognition with Whisper, a cloned voice with XTTS-v2 and long-term memory in ChromaDB. Nothing leaves your network.
- **Cloud brain:** the robot calls [OpenRouter](https://openrouter.ai) directly. It has no long-term memory.

## What it does

- Wake word "Hey TARS" runs on the chip (microWakeWord, TFLite Micro). A push-to-talk button is the fallback.
- OLED eyes with 17 emotions that follow the conversation, plus short synthesized chimes.
- Agent: the model can act on the hardware (take or save a photo, change the volume, voice effect or wake word) and only remembers actions that were confirmed.
- Rules: a second loop that runs on the robot itself. "Warn me if the room goes above 28 degrees" becomes a rule that watches the sensors and speaks or messages you by itself, even when the Mac is off.
- Google Calendar: ask what is next or whether you are free, and add, move or delete events by voice after a spoken confirmation. Only the local model on your Mac can reach it.
- Room sensor: a BME680 reports temperature, humidity, pressure and a raw gas reading, and TARS can answer questions about the room.
- Camera: ask "what do you see?" and the model asks for a picture and answers from it. Pictures can also be sent to Telegram.
- Spoken answers with a deep "TARS" voice effect.
- Telegram bot, serial console and a web control panel (settings, camera view, persona, memory).
- Optional microSD card for settings, persona, conversation history, logs and the web page files.

## Hardware

| Part | Notes |
|---|---|
| Seeed XIAO ESP32-S3 Sense | 8 MB PSRAM, PDM microphone and OV2640 camera on board |
| SH1106 1.3" I2C OLED | the eyes |
| MAX98357A I2S amplifier + 4 Ω 3 W speaker | add a 100–470 µF capacitor on the amp supply |
| Push button | optional fallback to wake word |
| microSD card (FAT32) | optional |

USB powered. Pin map and tips: [docs/wiring.md](docs/wiring.md).

## Quick start

### 1. Build and flash the firmware

You need [PlatformIO](https://platformio.org) (VS Code extension or CLI).

```bash
cd firmware
cp include/secrets.example.h include/secrets.h   # then edit it: WiFi, and optionally OpenRouter / Telegram
pio run -e tars -t upload
pio device monitor
```

`secrets.h` is git-ignored. Do not commit it. The first build downloads the pioarduino platform, which is required for Arduino-ESP32 core 3.x.

### 2. (Optional) microSD card

Format it FAT32, create `/tars/web/` and copy `web/index.html`, `web/app.js` and `web/style.css` into it. See [docs/sd-card.md](docs/sd-card.md). The web panel at `http://<robot-ip>/` needs these files.

### 3. Local brain on your computer

Requirements: a Mac (or Linux) with enough memory for a 12B model, [Ollama](https://ollama.com), Python 3.11+, and a few seconds of a voice sample for the voice clone.

```bash
ollama pull gemma4:12b
ollama pull nomic-embed-text
cd server
python3 -m venv .venv && source .venv/bin/activate
pip install -r requirements.txt
# put a clean 10-30 s voice sample next to the script as tars_ref.wav
cp .env.example .env && chmod 600 .env
openssl rand -hex 24                 # make a token: put it in .env as TARS_TOKEN=... and in secrets.h as TARS_SERVER_TOKEN
python tars_server.py
```

The server listens on port 8000 and uses the stock `gemma4:12b` model, so there is nothing to build: the robot sends its own persona, tools and sensor readings with each request (set `TARS_MODEL` to use another Ollama model). Add `#define TARS_SERVER_TOKEN "<the same token>"` to `firmware/include/secrets.h`. On Apple silicon the voice runs on the GPU; set `TARS_TTS_DEVICE=cpu` to force the CPU.

Point the robot at it: edit `LLM_LOCAL_URL` in `firmware/include/config.h`, or use the console (`llm url http://<your-computer-ip>:8000`) or the System tab of the web panel, then run `llm test`. Switch backends any time with `llm local` and `llm cloud`.

Details: [docs/local-brain.md](docs/local-brain.md). Every request and reply: [docs/tars_api_endpoints.md](docs/tars_api_endpoints.md).

## High level architecture diagram
![image info](architecture.JPG)


## End to End request flow diagram
![image info](end_to_end_request_flow.jpg)

## Documentation

| | |
|---|---|
| [docs/commands.md](docs/commands.md) | Serial, Telegram and button commands with examples |
| [docs/self-checks.md](docs/self-checks.md) | How each feature verifies its own result instead of trusting it |
| [docs/calendar.md](docs/calendar.md) | Google Calendar (read, add, change, delete events) through the local server |
| [docs/gmail.md](docs/gmail.md) | Gmail (read the inbox, save drafts; never sends) through the local server |
| [docs/rules.md](docs/rules.md) | The rule loop: automations that run on the robot |
| [docs/wiring.md](docs/wiring.md) | Pin map and wiring notes |
| [docs/wake-word.md](docs/wake-word.md) | How the wake word works and how to tune it |
| [docs/local-brain.md](docs/local-brain.md) | The TARS server and the local/cloud switch |
| [docs/tars_api_endpoints.md](docs/tars_api_endpoints.md) | Server API reference |
| [docs/sd-card.md](docs/sd-card.md) | Files kept on the card |
| [docs/telegram.md](docs/telegram.md) | Setting up the Telegram bot |
| [docs/web.md](docs/web.md) | The web control panel |
| [PLAN.md](PLAN.md) | Design decisions and project phases |

## Security notes

- The robot's web panel and the TARS server have **no password**. Run them on a trusted home network only and never expose them to the internet.
- The Telegram bot answers only the chat id you put in `secrets.h`.
- WiFi and API keys live only in `firmware/include/secrets.h`, which is never committed or written to the SD card. Use a dedicated OpenRouter key with a low credit limit.
- Anything you say to the robot is sent to your server (local brain) or to OpenRouter and its model provider (cloud brain).

## Credits and licenses

- Code in this repository: [MIT](LICENSE).
- `firmware/lib/micro_speech_features`: Apache-2.0, from ESPHome's esp-micro-speech-features.
- Wake-word framework: [microWakeWord](https://github.com/kahrendt/microWakeWord) by Kevin Ahrendt. The "Hey TARS" model (`hey_tars.tflite`, also embedded as `firmware/models/wake.tflite`) is by Fabio Garavini; check its license before redistributing it.
- Voice cloning uses [Coqui XTTS-v2](https://github.com/idiap/coqui-ai-TTS), whose model license is non-commercial. You are responsible for the voice sample you clone: use only audio you have the right to use.
- TARS is a character from the film *Interstellar*. This is a fan project and is not affiliated with the film's rights holders.
