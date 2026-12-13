# Local brain (the TARS server on the Mac)

TARS can hear, think, remember and speak with software running on the Mac instead of OpenRouter. The Mac runs `tars_server.py` (a copy is in `server/`; the working copy lives in `~/workspace/tars_voice/`). The robot talks to it over plain HTTP on the home network.

## What runs where

| Job | Local mode (the Mac) | Cloud mode (OpenRouter) |
|---|---|---|
| Speech to text | Whisper `base.en` on the Mac | Gemini, inside the same request |
| Thinking, pictures | Ollama `tars` (gemma3:12b), reads pictures | Gemini |
| Long-term memory | ChromaDB on the Mac (the only memory) | none |
| Conversation history | kept by the server (session `tars`) | kept on the SD card |
| Persona | the `tars` model plus the server's robot rules | `persona.txt` on the card (web Persona tab) |
| Voice | XTTS-v2 in the cloned voice | Gemini TTS |

The face (emotion), the camera "look" step and the on-device voice effect (`fx`) work the same in both modes. The cloned voice already has its own character, so you may want `fx off` or gentler settings in local mode.

## Setup
1. Start the server on the Mac from its folder (it prints `4/4 Loading Whisper...` and then `Uvicorn running on http://0.0.0.0:8000`):
   ```bash
   cd ~/workspace/tars_voice && .venv/bin/python tars_server.py
   ```
   Restart it whenever `tars_server.py` changes. Ollama must be running with the `tars` and `nomic-embed-text` models, and the Mac must stay awake.
2. The address is `LLM_LOCAL_URL` in `firmware/include/config.h` (`http://192.168.1.25:8000`). Give the Mac a fixed address on the router.
3. Check the link with `llm test` (console), `/llm test` (Telegram) or **Test the Mac** on the web System tab. It reports how many facts the server remembers.

## Switching
- Web page, System tab, **Brain**: Local or Cloud, server address, **Apply**, **Test the Mac**.
- Console: `llm local`, `llm cloud`, `llm test`, `llm url http://<ip>:8000`.
- Telegram: `/llm local`, `/llm cloud`, `/llm test`.
- The choice and address are saved with `save` (the `brain` block of `/tars/config.json`). If an older config still has port 11434 (Ollama) it is ignored. There is no automatic fallback: if the Mac is off, requests fail after about 3 seconds with a message that suggests `/llm cloud`.

## How the firmware talks to the server
| Request | Body (JSON) | Answer |
|---|---|---|
| `POST /chat` | `session`, `emotions` (the faces TARS can show), and one of `prompt` (text), `audio` (base64 16 kHz WAV), plus optionally `image` (base64 JPEG) and `heard` (what to store as the user's message) | `heard`, `reply`, `emotion`, `look`, `memories` |
| `POST /ask` | `{"say": "text", "format": "pcm"}` | raw 24 kHz 16-bit mono PCM, streamed sentence by sentence |
| `GET /memory`, `POST /memory/forget {"n": 2 \| "all"}` | | the facts, oldest first |
| `POST /history/clear` | `{"session": "tars"}` | |
| `GET /health` | | status and number of memories |

`/chat` with only `prompt` and no `emotions`, and `/ask` with only `prompt`, behave as before for the iPhone Shortcut. When the robot's answer needs the camera, the server returns `look: true` with a short filler, nothing is stored yet, and the firmware asks again with the picture. The turn is stored (history and memory) only once it has a real answer.

## Notes
- Expect roughly 5 to 6 seconds for the answer (Whisper plus the model) and a few more seconds before the first words, because XTTS runs on the CPU. The first sentence is spoken while the next is generated.
- Whisper sometimes mishears "TARS" (for example "Taz"); the server gives it a hint, and the model usually copes.
- Anyone on the network can reach the server (no password), so keep it on the home network.
- Memory commands (`memory`, `forget`, `/memory`, `/forget`, the web Memory list) always talk to the server, in either mode, as long as it is reachable.
