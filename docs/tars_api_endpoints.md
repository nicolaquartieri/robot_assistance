# TARS Local Network API Endpoints (`192.168.1.25`)

Complete reference with `curl` examples, every request field and every reply field, for the endpoints on your MacBook Pro (`192.168.1.25`).

* Section 1: the TARS server (`tars_server.py`, port **8000**). This is what the desk robot and your iPhone Shortcut use. It adds ChromaDB long-term memory, the Humor/Honesty/Discretion settings, Whisper speech-to-text and Bill Irwin's cloned XTTS-v2 voice (running on the M4 GPU, `TARS_TTS_DEVICE=cpu` forces the CPU).
* Section 2: Ollama directly (port **11434**), without memory or voice. The robot does not use it any more.

There is no authentication: keep both ports LAN-only.

---

## 1. TARS Voice & Memory Server (`http://192.168.1.25:8000`)

### 1.0 The request body (shared by `/chat` and `/ask`)

Both endpoints take the same JSON object. Every field is optional on its own, but each endpoint needs at least one of the fields it reads.

| Field | Type | Default | Used by | Meaning |
|---|---|---|---|---|
| `prompt` | string | none | `/chat`, `/ask` | The user's text. Optional when `audio` is sent. |
| `audio` | string | none | `/chat` (robot mode) | Base64 of a **WAV** file (16-bit mono PCM, any rate, 16 kHz recommended). Transcribed with Whisper `base.en`. If both `audio` and `prompt` are sent, the audio wins. |
| `image` | string | none | `/chat` (robot mode) | Base64 of a JPEG attached to this turn. The model answers from it. |
| `heard` | string | none | `/chat` (robot mode) | What to store in history and memory as the user's message when it differs from `prompt`. Example: the prompt is "describe the picture" but the stored line is the earlier spoken question. |
| `session` | string | `"default"` | `/chat`, `/ask`, `/history/clear` | Name of the conversation history. Each session keeps its own last 10 messages. The robot uses `"tars"`, the iPhone uses `"default"`. Long-term memory (ChromaDB) is shared by all sessions. |
| `emotions` | array of strings | none | `/chat` | The faces the client can show. **Sending it switches `/chat` to robot mode** (structured reply with `emotion` and `look`). Without it `/chat` is the plain text endpoint. |
| `say` | string | none | `/ask` | Speak exactly this text: no model, no history, no memory. |
| `format` | string | `"wav"` | `/ask` | `"wav"`: 44-byte header followed by PCM. `"pcm"`: raw PCM, no header. |

Audio format of every `/ask` reply: **24 000 Hz, 16-bit signed little-endian, mono**.

The robot sends these 17 emotions: `neutral, happy, sad, angry, curious, confused, thinking, sleepy, surprised, listening, laughing, love, wink, smug, skeptical, scared, scanning`. The server only accepts values from the list you send and falls back to `neutral`.

Errors use FastAPI's shape `{"detail": "..."}`:

| Status | When |
|---|---|
| 422 | Missing or malformed field (no `prompt`/`audio`, empty `say`, bad `n`). |
| 404 | `POST /memory/forget` with a number that does not exist. |
| 500 | Model or speech-to-text failure (check the server terminal). |

---

### 1.1 `POST /chat` — plain text reply (iPhone, terminals, automations)
* **URL:** `http://192.168.1.25:8000/chat`
* **Description:** Memory retrieval, rolling history and background fact extraction, no voice. Used when `emotions` is **not** sent.
* **Request fields:** `prompt` (required), `session` (optional).
* **Request Example:**
```bash
curl -X POST http://192.168.1.25:8000/chat \
  -H "Content-Type: application/json" \
  -d '{"prompt": "What is my name and what is your current humor setting?"}'
```
* **Response fields:**

| Field | Type | Meaning |
|---|---|---|
| `reply` | string | TARS's answer. |
| `settings` | object | Current `Humor`, `Honesty`, `Discretion` (percent strings). |

* **Response Example:**
```json
{
  "reply": "Your name is Nicolas. My humor setting is currently at 90 percent, which explains why I am still answering obvious questions.",
  "settings": { "Humor": "90%", "Honesty": "90%", "Discretion": "85%" }
}
```

---

### 1.2 `POST /chat` — robot mode (text, voice or picture in, structured reply out)
* **Description:** Triggered by sending `emotions`. The model is told it is a desk robot: it answers with at most two short spoken sentences, picks an expression and may ask for the camera. Whisper transcribes `audio`. The model runs with a JSON schema, so the reply is always valid.
* **Request fields:** `emotions` (required), and at least one of `prompt` / `audio`. Optional: `image`, `heard`, `session`.

**a) Text question**
```bash
curl -X POST http://192.168.1.25:8000/chat \
  -H "Content-Type: application/json" \
  -d '{
    "session": "tars",
    "emotions": ["neutral","happy","sad","angry","curious","confused","thinking","sleepy","surprised","listening","laughing","love","wink","smug","skeptical","scared","scanning"],
    "prompt": "What is two plus two?"
  }'
```

**b) Spoken question** (`audio` is the base64 of a WAV file)
```bash
AUDIO=$(base64 -i question.wav | tr -d '\n')
curl -X POST http://192.168.1.25:8000/chat \
  -H "Content-Type: application/json" \
  -d "{\"session\":\"tars\",\"emotions\":[\"neutral\",\"happy\",\"smug\"],\"audio\":\"$AUDIO\"}"
```

**c) Camera follow-up** (the picture is attached and `heard` keeps the original question in history)
```bash
IMG=$(base64 -i photo.jpg | tr -d '\n')
curl -X POST http://192.168.1.25:8000/chat \
  -H "Content-Type: application/json" \
  -d "{\"session\":\"tars\",\"emotions\":[\"neutral\",\"curious\"],\"prompt\":\"What do you see?\",\"heard\":\"What do you see?\",\"image\":\"$IMG\"}"
```

* **Response fields:**

| Field | Type | Meaning |
|---|---|---|
| `heard` | string | What the user said: the Whisper transcript when `audio` was sent, otherwise `heard`/`prompt`. Empty string when the audio had no intelligible speech (then `reply` is also empty). |
| `reply` | string | What TARS says aloud. Send it to `/ask` with `say` to hear it. Empty if nothing was heard. |
| `emotion` | string | One of the `emotions` you sent (`neutral` if the model picked something else). |
| `look` | boolean | `true` means "I need the camera": `reply` is only a filler like "Scanning.". Take a photo and call `/chat` again with `image`. Always `false` when an `image` was sent. A `look: true` turn is **not** saved to history or memory. |
| `memories` | integer | Number of facts in long-term memory. |
| `settings` | object | Current `Humor`, `Honesty`, `Discretion`. |

* **Response Example (a):**
```json
{
  "heard": "What is two plus two?",
  "reply": "Four. I would have used the whole sentence, but you are in a hurry.",
  "emotion": "smug",
  "look": false,
  "memories": 4,
  "settings": { "Humor": "90%", "Honesty": "90%", "Discretion": "85%" }
}
```
* **Response Example (b), a spoken sentence that also stores a fact:**
```json
{
  "heard": "Hello Taz, remember that my cat is called Luna.",
  "reply": "Noted. Luna, the cat. I will try to contain my excitement.",
  "emotion": "neutral",
  "look": false,
  "memories": 5,
  "settings": { "Humor": "90%", "Honesty": "90%", "Discretion": "85%" }
}
```
The fact is extracted in the background after the reply, so `memories` may grow by one a few seconds after the response.
* **Response Example, the model wants the camera:**
```json
{
  "heard": "What do you see?",
  "reply": "Scanning.",
  "emotion": "scanning",
  "look": true,
  "memories": 5,
  "settings": { "Humor": "90%", "Honesty": "90%", "Discretion": "85%" }
}
```
* **Response Example (c), after the picture:**
```json
{
  "heard": "What do you see?",
  "reply": "A desk, a cup of coffee and a very optimistic plant.",
  "emotion": "curious",
  "look": false,
  "memories": 5,
  "settings": { "Humor": "90%", "Honesty": "90%", "Discretion": "85%" }
}
```
* **Response Example, silence or noise in `audio`:**
```json
{ "heard": "", "reply": "", "emotion": "neutral", "look": false, "memories": 5,
  "settings": { "Humor": "90%", "Honesty": "90%", "Discretion": "85%" } }
```
* **Typical time:** about 5 to 6 seconds for text or voice, about 10 seconds with a picture.

---

### 1.3 `POST /ask` — voice (Bill Irwin's cloned voice)
Two modes, chosen by the body.

**a) Answer and speak: `{"prompt": ...}` (iPhone Shortcut)**
* **Description:** Retrieves memory, streams tokens from Ollama, synthesizes each sentence as soon as it is complete and streams back audio, then updates memory in the background.
* **Request fields:** `prompt` (required), `session` (optional). Not used: `say`, `format` (the reply is always WAV).
```bash
curl -X POST http://192.168.1.25:8000/ask \
  -H "Content-Type: application/json" \
  -d '{"prompt": "TARS, my name is Nicolas and set humor to 90 percent."}' \
  --output tars_reply.wav && afplay tars_reply.wav
```
* **Response:** `Content-Type: audio/wav`, chunked. 44-byte header (declares a huge length so players start immediately), then 24 kHz 16-bit mono PCM, one sentence at a time.

**b) Only speak this text: `{"say": ...}` (desk robot)**
* **Description:** No model, no history, no memory: it just speaks `say`, sentence by sentence. The robot sends the `reply` from `/chat` here.
* **Request fields:** `say` (required, non-empty), `format` (`"wav"` default or `"pcm"`).
```bash
curl -X POST http://192.168.1.25:8000/ask \
  -H "Content-Type: application/json" \
  -d '{"say": "Four. I would have used the whole sentence, but you are in a hurry.", "format": "pcm"}' \
  --output say.pcm
# play it on the Mac:
ffplay -f s16le -ar 24000 -ac 1 -nodisp -autoexit say.pcm
```
* **Response with `"format": "pcm"`:** `Content-Type: audio/L16;rate=24000`, no header: raw signed 16-bit little-endian mono samples at 24 000 Hz (48 000 bytes per second of speech). The first bytes arrive after the first sentence is synthesized (about 2 to 3 seconds).
* **Response with `"format": "wav"` (or omitted):** the same samples with the 44-byte WAV header in front.
* **Error:** `{"detail": "say is empty"}` (422) when `say` has no text.

---

### 1.4 `GET /memory` — list the remembered facts
* **URL:** `http://192.168.1.25:8000/memory`
* **Description:** The long-term facts in ChromaDB, oldest first. Position in the list (starting at 1) is the number that `/memory/forget` takes.
* **Request Example:**
```bash
curl http://192.168.1.25:8000/memory
```
* **Response fields:** `count` (integer), `facts` (array of strings).
* **Response Example:**
```json
{
  "count": 3,
  "facts": [
    "User's name is Nicolas.",
    "User's cat is named Luna.",
    "User prefers humor at 90 percent."
  ]
}
```

---

### 1.5 `POST /memory/forget` — delete facts
* **URL:** `http://192.168.1.25:8000/memory/forget`
* **Request field:** `n`: a 1-based number from `GET /memory`, or the string `"all"`.
* **Request Examples:**
```bash
curl -X POST http://192.168.1.25:8000/memory/forget -H "Content-Type: application/json" -d '{"n": 2}'
curl -X POST http://192.168.1.25:8000/memory/forget -H "Content-Type: application/json" -d '{"n": "all"}'
```
* **Response fields:** `forgotten` (how many were deleted), `count` (how many remain).
* **Response Examples:**
```json
{ "forgotten": 1, "count": 2 }
```
```json
{ "forgotten": 3, "count": 0 }
```
* **Errors:** `{"detail": "no such number"}` (404) if `n` is out of range; `{"detail": "n must be a number or \"all\""}` (422) for any other string.

---

### 1.6 `POST /history/clear` — start a fresh conversation
* **URL:** `http://192.168.1.25:8000/history/clear`
* **Description:** Forgets the short-term conversation (last 10 messages) of one session. Long-term memory is **not** touched.
* **Request field:** `session` (default `"default"`).
* **Request Example:**
```bash
curl -X POST http://192.168.1.25:8000/history/clear \
  -H "Content-Type: application/json" -d '{"session": "tars"}'
```
* **Response Example:**
```json
{ "cleared": "tars" }
```

---

### 1.7 `GET /health` — status and memory count
* **URL:** `http://192.168.1.25:8000/health`
* **Description:** Reachability check; the robot's `llm test` command and the web System tab use it.
* **Request Example:**
```bash
curl http://192.168.1.25:8000/health
```
* **Response fields:** `status` (always `"online"`), `memories_stored` (integer), `settings` (Humor/Honesty/Discretion).
* **Response Example:**
```json
{
  "status": "online",
  "memories_stored": 4,
  "settings": { "Humor": "90%", "Honesty": "90%", "Discretion": "85%" }
}
```

---

### 1.8 `GET /docs` — interactive Swagger web UI
* **URL:** `http://192.168.1.25:8000/docs`
* **Description:** FastAPI's browser dashboard. Lists all the endpoints above with their schemas and lets you try them without `curl`.

---

### 1.9 How the robot uses these endpoints

1. Wake word or button: the robot records, then sends `POST /chat` with `audio` (16 kHz WAV), `emotions` and `session: "tars"`.
2. If `look` is true it shows the filler, takes a photo and sends `POST /chat` again with `image` and `heard`.
3. It shows `emotion` on the face and sends `reply` to `POST /ask {"say": ..., "format": "pcm"}`, playing the PCM as it arrives.
4. Memory commands (`memory`, `forget`, Telegram `/memory`, web Memory list) call `GET /memory` and `POST /memory/forget`; `clear` calls `POST /history/clear`.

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
