# TARS Local Network API Endpoints (`192.168.1.25`)

Complete reference with `curl` examples, every request field and every reply field, for the endpoints on your MacBook Pro (`192.168.1.25`).

* Section 1: the TARS server (`tars_server.py`, port **8000**). The desk robot, your iPhone Shortcut and any script use it. It adds ChromaDB long-term memory, the Humor/Honesty/Discretion settings, Whisper speech-to-text and Bill Irwin's cloned XTTS-v2 voice (on the M4 GPU; `TARS_TTS_DEVICE=cpu` forces the CPU). The model is the stock `gemma4:12b` (`TARS_MODEL`).
* Section 2: Ollama directly (port **11434**), without memory or voice. The robot does not use it.

## Authentication

Set `TARS_TOKEN` in the server's `.env` file (or its environment) before you start it. Then every **robot endpoint** needs the header `Authorization: Bearer <token>`, and a missing or wrong token gets `401 {"detail": "missing or wrong token"}`:

| Needs the token | Open (no token) |
|---|---|
| `POST /agent`, `POST /agent/confirm`, `GET /memory`, `POST /memory/forget`, `POST /history/clear` | `POST /chat`, `POST /ask`, `GET /health`, `GET /docs` |

Without `TARS_TOKEN` the server accepts everyone (and prints a warning at start). The token travels in plain text over HTTP, so this protects against other devices on your network, not against someone sniffing your WiFi. Keep both ports LAN-only. On the robot the same value is `TARS_SERVER_TOKEN` in `secrets.h`.

In the examples below, `$TOKEN` is that token (`export TOKEN=...`).

---

## 1. TARS Voice & Memory Server (`http://192.168.1.25:8000`)

### 1.0 How a robot turn works (the agent flow)

The robot defines the agent (persona, tools, sensors); the server only runs the model and the memory. A turn is at most two WiFi requests:

1. `POST /agent`: the robot sends its persona, tool list, sensor snapshot and the user's words (text or audio, optionally a picture). The server recalls memories, runs the model and answers with either the final reply, or hardware `tool_calls` and a `pending_id`.
2. The robot runs the tools on its own hardware (no network) and records what happened.
3. `POST /agent/confirm`: the robot reports the results (and the picture, if a tool took one). The server gets the final answer from the model and **only now updates memory** (and only if at least one tool succeeded).
4. `POST /ask {"say": reply}`: the voice, downloaded as audio.

If no hardware is needed, step 1 returns the final reply and steps 2 and 3 are skipped. A pending turn expires after **90 seconds**.

---

### 1.1 `POST /agent`: request 1 of a turn (token)

* **URL:** `http://192.168.1.25:8000/agent`
* **Request fields:**

| Field | Type | Required | Meaning |
|---|---|---|---|
| `system` | string | yes | The agent definition: persona and output rules. Owned by the robot's firmware. |
| `tools` | array | no | Hardware tools in OpenAI/Ollama function format (`{"type":"function","function":{"name","description","parameters"}}`). Owned by the firmware. The server adds its own `recall_memory` tool on top. Empty or missing: the model can only answer. |
| `emotions` | array of strings | no (default `["neutral"]`) | The faces the robot can show. The reply's `emotion` is always one of these. |
| `prompt` | string | one of `prompt` / `audio` / `image` | Typed text. |
| `audio` | string | | Base64 of a **WAV** file (16-bit mono PCM, 16 kHz recommended), transcribed with Whisper `base.en`. If both `audio` and `prompt` are sent, the audio wins. |
| `image` | string | | Base64 JPEG the user sent (for example a Telegram photo). |
| `heard` | string | no | What to keep as the user's message in history and memory when it differs from `prompt`. |
| `snapshot` | object | no | Sensor and device state at the start of the turn. Free-form: the server shows it to the model as "Robot state". The robot includes the room readings (`temperature_c`, `humidity_percent`, `pressure_hpa`, `gas_resistance_kohm`, when the BME680 is present) and a `rules` list. |
| `session` | string | no (default `"tars"`) | Conversation history to use. Long-term memory is shared by all sessions. |

* **Request Example** (text, with two of the nine tools the robot defines today, shortened persona):
```bash
curl -X POST http://192.168.1.25:8000/agent \
  -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
  -d '{
    "session": "tars",
    "system": "You are TARS, the former Marine Corps robot ... Output: the reply is JSON with \"actions\", \"text\" and \"emotion\" ...",
    "emotions": ["neutral","happy","sad","angry","curious","confused","thinking","sleepy","surprised","laughing","love","wink","smug","skeptical","scared"],
    "snapshot": {"trigger":"voice","uptime_s":900,"wifi_rssi_dbm":-55,"volume_percent":50,"voice_effect":true,
                 "wake_word_enabled":true,"mic_level_percent":3,"button_pressed":false,"sd_card":true,
                 "camera_resolution":"vga","temperature_c":21.4,"humidity_percent":48.2,"pressure_hpa":1013.6,
                 "gas_resistance_kohm":112.5,"rules":["warm: temperature > 28.0, cooldown 60 s"],"clock":"20261213_101500"},
    "tools": [
      {"type":"function","function":{"name":"take_photo","description":"Take a picture with the camera and look at it.","parameters":{"type":"object","properties":{},"required":[]}}},
      {"type":"function","function":{"name":"set_volume","description":"Set the speaker volume.","parameters":{"type":"object","properties":{"percent":{"type":"integer","minimum":0,"maximum":100}},"required":["percent"]}}}
    ],
    "prompt": "Set the volume to 30 percent."
  }'
```
Spoken question instead of text: replace `prompt` with `"audio": "'"$(base64 -i question.wav | tr -d '\n')"'"`. A picture the user sent: add `"image": "<base64 jpeg>"` and a `prompt`.

* **Response fields:**

| Field | Type | Meaning |
|---|---|---|
| `heard` | string | What the user said: the Whisper transcript when `audio` was sent. Empty string when the audio held no intelligible speech (then `reply` is empty too and nothing is stored). |
| `reply` | string | The final answer to speak. **Empty when `tool_calls` is non-empty** (the answer comes from `/agent/confirm`). |
| `emotion` | string | One of `emotions` (`neutral` when the model picked something else). |
| `tool_calls` | array | Hardware actions to run, each `{"id": "c1", "name": "set_volume", "arguments": {"percent": 30}}`. Empty array when none. |
| `pending_id` | string or null | Pass it to `/agent/confirm`. `null` when `tool_calls` is empty. |
| `memories` | integer | Number of facts in long-term memory. |
| `settings` | object | Current `Humor`, `Honesty`, `Discretion`. |

* **Response Example, hardware needed** (about 4 s):
```json
{
  "heard": "Set the volume to 30 percent.",
  "reply": "",
  "emotion": "thinking",
  "pending_id": "23468e3ea317",
  "tool_calls": [ { "id": "c1", "name": "set_volume", "arguments": { "percent": 30 } } ],
  "memories": 9,
  "settings": { "Humor": "75%", "Honesty": "90%", "Discretion": "85%" }
}
```
* **Response Example, no hardware** (the turn is complete; memory is updated in the background):
```json
{
  "heard": "What is my favourite colour?",
  "reply": "Your favorite color is green. I have a very reliable memory for such data.",
  "emotion": "smug",
  "tool_calls": [],
  "pending_id": null,
  "memories": 10,
  "settings": { "Humor": "75%", "Honesty": "90%", "Discretion": "85%" }
}
```
* **Response Example, several actions in one request** ("Turn off the voice effect and the wake word"):
```json
{
  "heard": "Turn off the voice effect and the wake word.",
  "reply": "",
  "emotion": "neutral",
  "pending_id": "d222396ad371",
  "tool_calls": [
    { "id": "c1", "name": "set_voice_effect", "arguments": { "enabled": false } },
    { "id": "c2", "name": "set_wake_word",    "arguments": { "enabled": false } }
  ],
  "memories": 9,
  "settings": { "Humor": "75%", "Honesty": "90%", "Discretion": "85%" }
}
```
* **Response Example, the camera** ("What do you see?"): `tool_calls` holds `{"id":"c1","name":"take_photo","arguments":{}}`; the picture goes back in the confirm request.
* **Response Example, silence or noise in `audio`:**
```json
{ "heard": "", "reply": "", "emotion": "neutral", "tool_calls": [], "pending_id": null, "memories": 9 }
```
* **Errors:** `401` bad or missing token; `422 {"detail":"nothing to answer: send prompt, audio or image"}`; `500` model or speech-to-text failure (see the server terminal).

---

### 1.2 `POST /agent/confirm`: request 2, the tool results (token)

* **URL:** `http://192.168.1.25:8000/agent/confirm`
* **Request fields:**

| Field | Type | Required | Meaning |
|---|---|---|---|
| `pending_id` | string | yes | From `/agent`. Valid once, for 90 seconds. |
| `results` | array | yes | One entry per tool call (see below). |
| `image` | string | no | Base64 JPEG when a tool took a picture (`take_photo`). The model answers from it. |

Each `results` entry:

| Field | Type | Meaning |
|---|---|---|
| `id` | string | The `id` from `tool_calls` (`"c1"`). If missing, the entry is matched by `name`. |
| `name` | string | The tool name. |
| `ok` | boolean | Did it work? `false` makes the model say plainly that it failed. A call with no entry counts as failed. |
| `result` | string | What the robot observed, for example `volume is now 30 percent`. The model reads it. |

* **Request Example:**
```bash
curl -X POST http://192.168.1.25:8000/agent/confirm \
  -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
  -d '{
    "pending_id": "23468e3ea317",
    "results": [ { "id": "c1", "name": "set_volume", "ok": true, "result": "volume is now 30 percent" } ]
  }'
```
Camera example: `"results":[{"id":"c1","name":"take_photo","ok":true,"result":"picture taken, it is attached below"}], "image":"<base64 jpeg>"`.

* **Response fields:** `reply` (the final answer to speak), `emotion`, `memories`, `settings`. There are never more `tool_calls`: the confirm step only answers, so a turn can never exceed two requests.
* **Response Example, success** (about 3 s):
```json
{
  "reply": "Volume set to thirty percent. My internal systems are now compliant with your request.",
  "emotion": "neutral",
  "memories": 9,
  "settings": { "Humor": "75%", "Honesty": "90%", "Discretion": "85%" }
}
```
* **Response Example, a tool failed** (`"ok": false, "result": "the amplifier did not respond"`):
```json
{
  "reply": "The volume adjustment failed because the amplifier did not respond. It appears my hardware is experiencing a momentary lapse in cooperation.",
  "emotion": "skeptical",
  "memories": 9,
  "settings": { "Humor": "75%", "Honesty": "90%", "Discretion": "85%" }
}
```
* **Response Example, after a picture:**
```json
{
  "reply": "I see a red square on a white background. It is a very minimalist composition, Nico.",
  "emotion": "neutral",
  "memories": 9,
  "settings": { "Humor": "75%", "Honesty": "90%", "Discretion": "85%" }
}
```
* **Memory rule:** facts are extracted from the turn only if at least one tool reported `ok: true`. If every tool failed, the conversation is kept in the short-term history but nothing is stored long-term.
* **Errors:** `404 {"detail":"unknown or expired pending_id: start the turn again"}` (already used, older than 90 s, or the server restarted); `401` bad or missing token.

---

### 1.3 Tools the robot defines today

The list lives in the firmware (`firmware/src/agent.cpp`) and is sent in every `/agent` request, so adding a tool never needs a server change. The server also offers `recall_memory`, which it runs itself.

| Tool | Arguments | What the robot does | Typical `result` |
|---|---|---|---|
| `take_photo` | none | Captures a camera frame; the picture is sent back in `/agent/confirm` | `picture taken, it is attached below` |
| `save_photo` | none | Captures a frame and stores it in `/tars/photos/` on the SD card | `saved to the SD card as 20261213_101500_vga.jpg` |
| `set_volume` | `percent` (integer 0 to 100) | Sets the amplifier volume | `volume is now 30 percent` |
| `set_voice_effect` | `enabled` (boolean) | Turns the deep metallic voice effect on or off | `voice effect is now off` |
| `set_wake_word` | `enabled` (boolean) | Pauses or resumes listening for "Hey TARS" | `wake word listening is now off` |
| `create_rule` | `source`, `op`, `value`, `actions[]` (each `{type, text}`); optional `name`, `for_seconds`, `cooldown_seconds`, `between_from`, `between_to` | Validates and saves an automation rule that the robot then runs by itself (see [rules.md](rules.md)) | `rule warm added: temperature > 28.0, cooldown 60 s` |
| `list_rules` | none | Lists the rules | `warm: when temperature > 28.0, cooldown 60 s` (or `no rules`) |
| `delete_rule` | `name` | Deletes a rule | `rule warm deleted` |
| `set_rule_enabled` | `name`, `enabled` (boolean) | Turns a rule on or off | `rule warm disabled` |
| `get_events` (server) | `from_date`, optional `to_date`, `query` | Reads the Google Calendar, read only; only offered when `token.json` exists on the Mac (see [calendar.md](calendar.md)). The `/agent` and `/agent/confirm` replies then carry `"private": true` and the robot keeps the answer out of its history | not sent to the robot |
| `propose_event` (server) | `title`, `date` (YYYY-MM-DD), optional `time` (HH:MM, empty = all day), `duration_minutes`, `location`, `notes` | Saves a draft of a Google Calendar event and checks for overlaps; nothing is created. Offered only when the token has the write scope | not sent to the robot |
| `get_mail` (server) | optional `query` (Gmail search), `max_results` (1-8) | Numbered list of sender, subject, time, snippet. Read only; offered when `token_gmail.json` exists | not sent to the robot |
| `read_mail` (server) | `number` (from the last list) | Text of ONE e-mail, links shortened, quotes cut, 1500 chars max | not sent to the robot |
| `propose_email` (server) | `body`, `subject`, and `to` (full address) or `reply_to_number` | Saves an e-mail draft in memory; nothing reaches Gmail. Needs the compose scope | not sent to the robot |
| `confirm_email` / `cancel_email` (server) | none | Creates the draft in Gmail Drafts (read back and compared) / discards it. There is no tool that sends | not sent to the robot |
| `propose_change` (server) | `action` (`update`/`delete`), `date`, optional `query`, `new_title`, `new_date`, `new_time`, `duration_minutes`, `new_location` | Finds one existing event by day and title words and drafts changing or deleting it; refuses events with other attendees, several matches or events already over | not sent to the robot |
| `confirm_event` (server) | none | Carries out the draft (create, change or delete); refused in the turn that proposed it | not sent to the robot |
| `cancel_event` (server) | none | Discards the draft | not sent to the robot |
| `recall_memory` (server) | `query` (string) | Searches long-term memory on the Mac; never leaves the server | not sent to the robot |

The robot executes only the tools in its own table and validates the arguments itself. There is no raw GPIO access.

---

### 1.4 `POST /ask`: voice (Bill Irwin's cloned voice, open)
Two modes, chosen by the body.

**a) Speak this text: `{"say": ...}` (the desk robot)**
* **Description:** No model, no history, no memory: it speaks `say`, sentence by sentence. The robot sends the `reply` from `/agent` or `/agent/confirm`.
* **Request fields:**

| Field | Type | Default | Meaning |
|---|---|---|---|
| `say` | string | required | The text to speak. |
| `format` | string | `"wav"` | `"pcm"`: raw samples, no header. `"wav"`: a 44-byte header, then the same samples. |

```bash
curl -X POST http://192.168.1.25:8000/ask \
  -H "Content-Type: application/json" \
  -d '{"say": "Volume set to thirty percent.", "format": "pcm"}' --output say.pcm
ffplay -f s16le -ar 24000 -ac 1 -nodisp -autoexit say.pcm
```
* **Response with `"format": "pcm"`:** `Content-Type: audio/L16;rate=24000`, no header: signed 16-bit little-endian mono samples at **24 000 Hz** (48 000 bytes per second of speech). The first bytes arrive after the first sentence is synthesized (about 1.5 to 2.5 s on the GPU).
* **Response with `"format": "wav"`:** `Content-Type: audio/wav`, the same samples with the WAV header in front.
* **Error:** `422 {"detail":"say is empty"}`.

**b) Answer and speak: `{"prompt": ...}` (iPhone Shortcut)**
* **Description:** Retrieves memory, streams tokens from Ollama with the built-in TARS persona, synthesizes each sentence as soon as it is complete and streams back WAV, then updates memory in the background. Not tool-aware.
* **Request fields:** `prompt` (required), `session` (default `"default"`). Always returns WAV.
```bash
curl -X POST http://192.168.1.25:8000/ask \
  -H "Content-Type: application/json" \
  -d '{"prompt": "TARS, my name is Nicolas and set humor to 90 percent."}' \
  --output tars_reply.wav && afplay tars_reply.wav
```

---

### 1.5 `POST /chat`: plain text reply (iPhone, terminals, automations; open)
* **URL:** `http://192.168.1.25:8000/chat`
* **Description:** Memory retrieval, rolling history and background fact extraction, no voice, no tools. (The desk robot uses `/agent` instead.)
* **Request fields:** `prompt` (required), `session` (default `"default"`).
```bash
curl -X POST http://192.168.1.25:8000/chat -H "Content-Type: application/json" \
  -d '{"prompt": "Say hello in one sentence."}'
```
* **Response fields:** `reply` (string), `settings` (object).
```json
{
  "reply": "Hello, Nicolas; I am operational and my humor is currently set to seventy-five percent.",
  "settings": { "Humor": "75%", "Honesty": "90%", "Discretion": "85%" }
}
```

---

### 1.6 `GET /memory`: list the remembered facts (token)
* **Description:** The long-term facts in ChromaDB, oldest first. The position in the list (starting at 1) is the number `/memory/forget` takes.
```bash
curl http://192.168.1.25:8000/memory -H "Authorization: Bearer $TOKEN"
```
* **Response fields:** `count` (integer), `facts` (array of strings).
```json
{ "count": 3, "facts": [ "User's name is Nicolas.", "User's cat is named Luna.", "User's favorite color is green." ] }
```

---

### 1.7 `POST /memory/forget`: delete facts (token)
* **Request field:** `n`: a 1-based number from `GET /memory`, or the string `"all"`.
```bash
curl -X POST http://192.168.1.25:8000/memory/forget -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" -d '{"n": 2}'
curl -X POST http://192.168.1.25:8000/memory/forget -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" -d '{"n": "all"}'
```
* **Response fields:** `forgotten` (how many were deleted), `count` (how many remain): `{ "forgotten": 1, "count": 2 }`
* **Errors:** `404 {"detail":"no such number"}`; `422 {"detail":"n must be a number or \"all\""}`.

---

### 1.8 `POST /history/clear`: start a fresh conversation (token)
* **Description:** Forgets the short-term conversation (last 10 messages) of one session. Long-term memory is not touched.
* **Request field:** `session` (default `"default"`).
```bash
curl -X POST http://192.168.1.25:8000/history/clear -H "Authorization: Bearer $TOKEN" \
  -H "Content-Type: application/json" -d '{"session": "tars"}'
```
* **Response:** `{ "cleared": "tars" }`

---

### 1.9 `GET /health`: status and memory count (open)
```bash
curl http://192.168.1.25:8000/health
```
* **Response fields:** `status` (always `"online"`), `memories_stored` (integer), `settings`.
```json
{ "status": "online", "memories_stored": 4, "settings": { "Humor": "90%", "Honesty": "90%", "Discretion": "85%" } }
```

---

### 1.10 `GET /docs`: interactive Swagger web UI
* **URL:** `http://192.168.1.25:8000/docs`. FastAPI's dashboard listing every endpoint and schema. The open endpoints can be tried there directly; the token endpoints answer 401 unless you add the header yourself (use `curl`).

---

### 1.11 What the robot sends on each interaction

1. Wake word or button: the robot records, then sends `POST /agent` with `audio` (16 kHz WAV), `system`, `tools`, `emotions`, `snapshot` and `session: "tars"`.
2. If `tool_calls` came back: it runs them, then sends `POST /agent/confirm` with the results (and the picture for `take_photo`).
3. It shows `emotion` on the face and sends `reply` to `POST /ask {"say": ..., "format": "pcm"}`, playing the PCM as it arrives.
4. `memory`, `forget` and `clear` call `GET /memory`, `POST /memory/forget` and `POST /history/clear`.

---

## 2. Direct Ollama Endpoints (`http://192.168.1.25:11434`)

These endpoints connect straight to Ollama on port `11434`. They bypass ChromaDB memory and Bill Irwin's voice, making them ideal for plugging your `tars` LLM into existing third-party apps.

### 2.1 `POST /v1/chat/completions` — OpenAI-Compatible Chat API
* **URL:** `http://192.168.1.25:11434/v1/chat/completions`
* **Description:** Mimics OpenAI's official API format so third-party apps (Open WebUI, Chatbox, VS Code extensions, or Python's `openai` library) can talk to your local `tars` model with zero code changes.
* **Request Example:**
```bash
curl -X POST http://192.168.1.25:11434/v1/chat/completions \
  -H "Content-Type: application/json" \
  -d '{
    "model": "tars",
    "messages": [
      {"role": "user", "content": "Give me a status report on the Endurance."}
    ]
  }'
```
* **Response Example:**
```json
{
  "id": "chatcmpl-123",
  "object": "chat.completion",
  "created": 1796925860,
  "model": "tars",
  "system_fingerprint": "fp_ollama",
  "choices": [
    {
      "index": 0,
      "message": {
        "role": "assistant",
        "content": "Hull integrity is at 100 percent. Life support is nominal, though your survival odds remain statistically unimpressive."
      },
      "finish_reason": "stop"
    }
  ],
  "usage": {
    "prompt_tokens": 180,
    "prompt_tokens_details": {
      "cached_tokens": 175
    },
    "completion_tokens": 29,
    "total_tokens": 209
  }
}
```

---

### 2.2 `POST /api/chat` — Ollama Native Chat API
* **URL:** `http://192.168.1.25:11434/api/chat`
* **Description:** Ollama's native multi-turn chat endpoint. Supports Ollama-specific parameters like `keep_alive` (to pin or unload models in your 48 GB RAM) and `options` (temperature, context length). Streams tokens by default unless `"stream": false` is passed.
* **Request Example:**
```bash
curl -X POST http://192.168.1.25:11434/api/chat \
  -H "Content-Type: application/json" \
  -d '{
    "model": "tars",
    "messages": [
      {"role": "user", "content": "Confirm your discretion setting."}
    ],
    "stream": false,
    "keep_alive": -1
  }'
```
* **Response Example:**
```json
{
  "model": "tars",
  "created_at": "2026-12-10T18:04:44.567101Z",
  "message": {
    "role": "assistant",
    "content": "Discretion is set to 85 percent. Anything you say stays strictly between us and my local SSD."
  },
  "done": true,
  "done_reason": "stop",
  "total_duration": 3003944084,
  "load_duration": 1394667,
  "prompt_eval_count": 175,
  "prompt_eval_cached_count": 0,
  "prompt_eval_duration": 1349312000,
  "eval_count": 28,
  "eval_duration": 1648613000
}
```

---

### 2.3 `GET /api/tags` — List Installed Local Models
* **URL:** `http://192.168.1.25:11434/api/tags`
* **Description:** Lists every local model currently available in Ollama on your MacBook Pro (`tars`, `gemma3:12b`, `nomic-embed-text`), along with their parameter sizes and disk footprints.
* **Request Example:**
```bash
curl http://192.168.1.25:11434/api/tags
```
* **Response Example:**
```json
{
  "models": [
    {
      "name": "nomic-embed-text:latest",
      "model": "nomic-embed-text:latest",
      "modified_at": "2026-12-10T17:28:37.851710447Z",
      "size": 274302450,
      "digest": "0a109f422b47e3a30ba2b10eca18548e944e8a23073ee3f3e947efcf3c45e59f",
      "details": {
        "parent_model": "",
        "format": "gguf",
        "family": "nomic-bert",
        "families": [
          "nomic-bert"
        ],
        "parameter_size": "137M",
        "quantization_level": "F16",
        "context_length": 2048,
        "embedding_length": 768,
        "runner": "ggml"
      },
      "capabilities": [
        "embedding"
      ]
    },
    {
      "name": "tars:latest",
      "model": "tars:latest",
      "modified_at": "2026-12-09T09:57:13.995263735Z",
      "size": 8164040354,
      "digest": "9e746458b79a36f0940ced855438eac329ecd7d3351f8a41821048252440ab0b",
      "details": {
        "parent_model": "gemma3:12b",
        "format": "gguf",
        "family": "gemma3",
        "families": [
          "gemma3",
          "clip"
        ],
        "parameter_size": "11.8B",
        "quantization_level": "Q4_K_M",
        "context_length": 131072,
        "embedding_length": 3840,
        "runner": "llamacpp"
      },
      "capabilities": [
        "completion",
        "vision"
      ]
    },
    {
      "name": "gemma3:12b",
      "model": "gemma3:12b",
      "modified_at": "2026-12-09T09:56:36.866444833Z",
      "size": 8164039732,
      "digest": "b92b218582c521ba287f38f1d6057dcd3c6cbff036f13cac97b5d861f5e58ec3",
      "details": {
        "parent_model": "dhiltgen/gemma3:12b-it-q4_K_M-llamacpp",
        "format": "gguf",
        "family": "gemma3",
        "families": [
          "gemma3",
          "clip"
        ],
        "parameter_size": "11.8B",
        "quantization_level": "Q4_K_M",
        "context_length": 131072,
        "embedding_length": 3840,
        "runner": "llamacpp"
      },
      "capabilities": [
        "completion",
        "vision"
      ]
    }
  ]
}
```

## GET /calendar/next

Bearer token like the other robot endpoints. Query: `hours` (default 24, max 72) and `limit` (default 5, max 10). Returns `{"configured": bool, "now": <epoch>, "events": [{"start": <epoch>, "end": <epoch>, "title": "..."}]}` with up to 5 timed events starting from now (all-day events are left out). The robot calls it once a day (first chance after 06:00, or at boot with nothing cached) for the `event` rule source and keeps the answer in RAM and in `/tars/agenda.json` on its SD card. `502` if Google fails.
