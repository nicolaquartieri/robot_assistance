# Local brain (the TARS server on the Mac)

TARS can hear, think, remember and speak with software running on the Mac instead of OpenRouter. The Mac runs `tars_server.py` (in `server/`; start it from that folder, because the memory, voice sample and settings are found by relative path). The robot talks to it over plain HTTP on the home network.

## The architecture in one picture

**The robot defines the agent. The Mac runs it.** The persona, the list of hardware tools and the sensor snapshot are all in the firmware (`persona.h`, `agent.cpp`) and travel with each request. The server uses a stock model (`gemma4:12b`), so there is no custom Ollama model to build.

A turn is at most **two WiFi requests**, plus one audio download for the voice:

```
ESP32                                   Mac (FastAPI -> Ollama + ChromaDB, all on localhost)
  | POST /agent  (persona, tools, sensor snapshot, text or audio, optional picture)
  |------------------------------------> memory lookup, model decides
  |<------------------------------------ {reply, emotion}                    <- no hardware needed: done in ONE request
  |                                      or {tool_calls, pending_id}
  | run the tools on the hardware (no network); check the result
  | POST /agent/confirm (pending_id, results, optional picture)
  |------------------------------------> model writes the answer, then memory is updated
  |<------------------------------------ {reply, emotion}
  | POST /ask {"say": reply, "format": "pcm"}   <- the voice, streamed back as audio
```

- **Memory is only written after the action is confirmed**, and only if at least one tool succeeded. A failed action is told to the user but not remembered.
- **Pending turns expire after 90 seconds.** If the confirm never arrives (reboot, WiFi lost) the server forgets the turn and writes nothing.
- **Tools are high-level actions** on the peripherals: `take_photo`, `save_photo` (SD card), `set_volume` (amp), `set_voice_effect`, `set_wake_word`. There is no raw GPIO, so the pins used by the display, amp, SD card, microphone, camera and button cannot be driven by the model. The robot runs only the tools in its own table (`firmware/src/agent.cpp`), whatever the server says.
- **Sensors in the snapshot:** volume, voice effect, wake word state, microphone level, button state, SD card present, camera resolution, WiFi signal, free memory, uptime, clock.

## What runs where

| Job | Local mode (the Mac) | Cloud mode (OpenRouter) |
|---|---|---|
| Speech to text | Whisper `base.en` on the Mac | Gemini, inside the same request |
| Thinking, pictures | Ollama `gemma4:12b`, reads pictures | Gemini |
| Hardware tools | yes (the agent flow above) | no: the cloud model only answers, and asks for the camera with the `look` flag |
| Long-term memory | ChromaDB on the Mac (the only memory) | none |
| Conversation history | kept by the server (session `tars`) | kept on the SD card |
| Persona | `persona.txt` on the card (web Persona tab) or the built-in one, plus the agent rules | the same persona plus the cloud rules |
| Voice | XTTS-v2 in the cloned voice (on the Mac's GPU) | Gemini TTS |

The face (emotion) and the on-device voice effect (`fx`) work the same in both modes. The cloned voice already has its own character, so you may want `fx off` or gentler settings in local mode.

## Setup
1. Pull the model once: `ollama pull gemma4:12b` (and keep `nomic-embed-text`, used for memory).
2. Make a token and put it in both places. On the Mac:
   ```bash
   openssl rand -hex 24
   ```
   In `firmware/include/secrets.h` add `#define TARS_SERVER_TOKEN "<token>"`. On the Mac put the same value in `.env` next to `tars_server.py` (copy `.env.example`; the file is git-ignored, keep it `chmod 600`):
   ```
   TARS_TOKEN=<token>
   ```
   ```bash
   cd ~/workspace/robot_assistance/server && .venv/bin/python tars_server.py
   ```
   Restart it whenever `tars_server.py` or `.env` changes. The Mac must stay awake. Without a token the server prints a warning and accepts anyone on the network. A variable set in the shell wins over `.env`.
3. The address is `LLM_LOCAL_URL` in `firmware/include/config.h` (`http://192.168.1.25:8000`). Give the Mac a fixed address on the router.
4. Check the link with `llm test` (console), `/llm test` (Telegram) or **Test the Mac** on the web System tab. It reports how many facts the server remembers.

Settings the server reads from the environment or from `.env`: `TARS_TOKEN`, `TARS_TIMEZONE`, `TARS_CALENDAR_IDS`, `TARS_MODEL` (default `gemma4:12b`), `TARS_EMBED_MODEL` (default `nomic-embed-text`), `TARS_TTS_DEVICE` (`mps` or `cpu`), `TARS_PORT`, `TARS_CHROMA_DIR`, `TARS_SETTINGS`.

## Switching
- Web page, System tab, **Brain**: Local or Cloud, server address, **Apply**, **Test the Mac**.
- Console: `llm local`, `llm cloud`, `llm test`, `llm url http://<ip>:8000`.
- Telegram: `/llm local`, `/llm cloud`, `/llm test`.
- The choice and address are saved with `save` (the `brain` block of `/tars/config.json`). There is no automatic fallback: if the Mac is off, requests fail after about 3 seconds with a message that suggests `/llm cloud`.

## Endpoints the firmware uses
| Request | Auth | Purpose |
|---|---|---|
| `POST /agent` | token | request 1 of a turn |
| `POST /agent/confirm` | token | request 2: the tool results |
| `POST /ask {"say": text, "format": "pcm"}` | open | the voice, raw 24 kHz 16-bit mono PCM streamed sentence by sentence |
| `GET /memory`, `POST /memory/forget`, `POST /history/clear` | token | memory and history |
| `GET /health` | open | status and number of memories |

Every field and reply is documented in [tars_api_endpoints.md](tars_api_endpoints.md). `/chat` (plain text) and `/ask` with a `prompt` stay open and unchanged for the iPhone Shortcut.

## Why tools are chosen through a JSON schema
Ollama's own tool-calling API does not work well with Gemma 4 here: with tools on, it often spends its whole token budget thinking and returns nothing (about one reply in three in testing). Combining tools with a JSON schema makes it never call a tool. So the server turns the robot's tool list into a JSON schema with an `actions` field, which is always valid and picked the right tool in every test. The robot still defines the tools in the standard function format.

## Notes
- Expect about 4 seconds for a plain answer and about 4 + 3 seconds for a turn with a tool, then the voice (about 2 to 3 seconds until the first words). The first sentence is spoken while the next is generated.
- Whisper sometimes mishears "TARS" (for example "Taz"); the server gives it a hint, and the model usually copes.
- Anyone on the network can reach the open endpoints, and the token travels in plain text over WiFi: keep the server on the home network.
- Memory commands (`memory`, `forget`, `/memory`, `/forget`, the web Memory list) always talk to the server, in either mode, as long as it is reachable.
- If you have an older `persona.txt` on the card, the agent flow strips its camera/JSON rules automatically. `persona reset` writes a clean file from `persona.h`.
- `embeddinggemma` did not load on Ollama 0.40.21 (tensor count error), so memory still uses `nomic-embed-text`. To switch later set `TARS_EMBED_MODEL` and run `reindex_memory.py` once with the server stopped.
