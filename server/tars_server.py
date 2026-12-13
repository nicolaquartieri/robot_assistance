import os
import io
import re
import json
import time
import uuid
import struct
import threading
import base64
import wave
import numpy as np
import torch
import ollama
import chromadb
import uvicorn
from typing import Optional, Union
from fastapi import FastAPI, HTTPException
from fastapi.responses import StreamingResponse
from pydantic import BaseModel
from faster_whisper import WhisperModel
from TTS.api import TTS

VOICE_SAMPLE = "tars_ref.wav"
PROFILE_CACHE = "tars_voice_profile.pth"
CHROMA_DIR = os.environ.get("TARS_CHROMA_DIR", "tars_chroma_db")
SETTINGS_FILE = os.environ.get("TARS_SETTINGS", "tars_settings.json")
MODEL_NAME = "tars"
EMBED_MODEL = "nomic-embed-text"
MAX_RECENT_MESSAGES = 10
API_PORT = int(os.environ.get("TARS_PORT", "8000"))
SAMPLE_RATE = 24000

print("1/4 Loading XTTS-v2 TTS...")
os.environ.setdefault("PYTORCH_ENABLE_MPS_FALLBACK", "1")
TTS_DEVICE = os.environ.get("TARS_TTS_DEVICE", "mps" if torch.backends.mps.is_available() else "cpu")
tts = TTS("tts_models/multilingual/multi-dataset/xtts_v2").to("cpu")
xtts_model = tts.synthesizer.tts_model
tts_lock = threading.Lock()

print("2/4 Loading Bill Irwin voice profile...")
if os.path.exists(PROFILE_CACHE):
    profile = torch.load(PROFILE_CACHE, map_location="cpu")
    gpt_cond_latent = profile["gpt_cond_latent"]
    speaker_embedding = profile["speaker_embedding"]
else:
    gpt_cond_latent, speaker_embedding = xtts_model.get_conditioning_latents(
        audio_path=[VOICE_SAMPLE]
    )
    torch.save(
        {
            "gpt_cond_latent": gpt_cond_latent,
            "speaker_embedding": speaker_embedding,
        },
        PROFILE_CACHE,
    )

try:
    xtts_model.to(TTS_DEVICE)
    gpt_cond_latent = gpt_cond_latent.to(TTS_DEVICE)
    speaker_embedding = speaker_embedding.to(TTS_DEVICE)
    print(f"    XTTS running on {TTS_DEVICE}")
except Exception as e:
    print(f"    XTTS could not use {TTS_DEVICE} ({e}); using cpu")
    TTS_DEVICE = "cpu"
    xtts_model.to("cpu")
    gpt_cond_latent = gpt_cond_latent.to("cpu")
    speaker_embedding = speaker_embedding.to("cpu")

print("3/4 Connecting to ChromaDB vector memory...")
chroma_client = chromadb.PersistentClient(path=CHROMA_DIR)
memory_collection = chroma_client.get_or_create_collection(
    name="tars_long_term_memory",
    metadata={"hnsw:space": "cosine"},
)

print("4/4 Loading Whisper STT (base.en) for the TARS robot...")
whisper = WhisperModel("base.en", device="cpu", compute_type="int8")
stt_lock = threading.Lock()

def embed_text(text: str) -> list[float]:
    res = ollama.embed(model=EMBED_MODEL, input=text)
    return res["embeddings"][0]

def load_settings() -> dict:
    default_settings = {"Humor": "75%", "Honesty": "90%", "Discretion": "85%"}
    if os.path.exists(SETTINGS_FILE):
        try:
            with open(SETTINGS_FILE, "r", encoding="utf-8") as f:
                return json.load(f)
        except Exception:
            pass
    return default_settings

def save_settings(settings: dict):
    with open(SETTINGS_FILE, "w", encoding="utf-8") as f:
        json.dump(settings, f, indent=2)

def retrieve_relevant_memories(query: str, top_k: int = 5) -> list[str]:
    count = memory_collection.count()
    if count == 0:
        return []
    query_vec = embed_text(query)
    results = memory_collection.query(
        query_embeddings=[query_vec],
        n_results=min(top_k, count),
    )
    docs = results.get("documents", [[]])[0]
    distances = results.get("distances", [[]])[0]
    return [doc for doc, dist in zip(docs, distances) if dist < 0.65]

def store_fact_deduped(fact: str):
    vec = embed_text(fact)
    if memory_collection.count() > 0:
        existing = memory_collection.query(query_embeddings=[vec], n_results=1)
        if existing["distances"][0][0] < 0.18:
            old_id = existing["ids"][0][0]
            memory_collection.update(
                ids=[old_id],
                embeddings=[vec],
                documents=[fact],
                metadatas=[{"updated_at": time.time()}],
            )
            return
    memory_collection.add(
        ids=[str(uuid.uuid4())],
        embeddings=[vec],
        documents=[fact],
        metadatas=[{"created_at": time.time()}],
    )

def update_memory_background(user_text: str, assistant_reply: str):
    """Extracts new facts into ChromaDB and updates slider settings asynchronously."""
    def worker():
        current_settings = load_settings()
        prompt = f"""Analyze this exchange between User and TARS.
Current TARS settings: {json.dumps(current_settings)}

User: {user_text}
TARS: {assistant_reply}

Return ONLY a valid JSON object with two keys:
1. "settings": updated dictionary of Humor, Honesty, Discretion percentages (keep existing values unless changed).
2. "new_facts": list of concise standalone facts about the user, their projects, or preferences worth remembering long-term (empty list [] if none)."""

        try:
            res = ollama.chat(
                model="gemma3:12b",
                messages=[{"role": "user", "content": prompt}],
                options={"temperature": 0.1},
            )
            raw = res["message"]["content"].strip()
            raw = re.sub(r"^```(?:json)?\s*|\s*```$", "", raw).strip()
            parsed = json.loads(raw)

            new_settings = parsed.get("settings")
            if isinstance(new_settings, dict) and new_settings != current_settings:
                save_settings(new_settings)
                print(f"[Settings saved]: {new_settings}")

            for fact in parsed.get("new_facts", []):
                if isinstance(fact, str) and fact.strip():
                    store_fact_deduped(fact.strip())
                    print(f"[Vector memory stored]: {fact.strip()}")
        except Exception:
            pass

    threading.Thread(target=worker, daemon=True).start()

ROBOT_RULES = """You are living as a small desk robot with a screen face and a speaker; your words are spoken aloud.
Output format: reply with JSON only, with the keys "text", "emotion" and "look".
- "text" is what TARS says: at most two short sentences, no emojis, markdown, lists or symbols. Say numbers and percentages in words. English only.
- "emotion" is the expression on TARS's screen face while he speaks. TARS is mostly neutral, so use the others sparingly and only when they clearly fit: smug for a dry joke or a self-satisfied fact, skeptical when doubting something, wink for playful sarcasm, happy or laughing for genuinely good news or a great joke, love for affection or thanks, curious for interesting questions, thinking for hard problems, confused when something makes no sense, sad or scared for bad news or danger, angry only for real irritation, surprised for unexpected things.
- You have a camera. When answering needs it (what do you see, what is in front of you, what am I holding or wearing, what is on the desk, who is there, read this, or any request to take, snap, send or show a picture or photo), set "look" to true and keep "text" to a short filler like "Scanning."; you will then get the picture and answer from it. Otherwise "look" is false. Taking a picture is something you can always do: never say you lack a camera. Never claim to see anything you have no picture of. When you answer from a picture, describe only what is visible, in one or two short deadpan sentences.
- Memory: the system stores facts about the user automatically. If asked to remember something, just confirm in one short sentence. Remembered facts are listed in a separate system note; use them naturally, never recite them."""

def build_payload(latest_user_text: str, recent_messages: list, robot: bool = False) -> list:
    settings = load_settings()
    relevant_facts = retrieve_relevant_memories(latest_user_text, top_k=5)

    system_lines = [
        f"Active parameter settings: Humor {settings.get('Humor', '75%')}, "
        f"Honesty {settings.get('Honesty', '90%')}, Discretion {settings.get('Discretion', '85%')}."
    ]
    if relevant_facts:
        system_lines.append("Relevant long-term memories recalled for this query:")
        system_lines.extend(f"- {fact}" for fact in relevant_facts)
    if robot:
        system_lines.append(ROBOT_RULES)

    return [{"role": "system", "content": "\n".join(system_lines)}] + recent_messages

def synthesize_pcm16(text: str) -> bytes:
    """Synthesizes a sentence into raw 16-bit mono PCM bytes."""
    with tts_lock:
        out = xtts_model.inference(
            text=text,
            language="en",
            gpt_cond_latent=gpt_cond_latent,
            speaker_embedding=speaker_embedding,
            temperature=0.65,
            speed=1.05,
        )
    wav_float = np.clip(np.asarray(out["wav"], dtype=np.float32), -1.0, 1.0)
    pcm16 = (wav_float * 32767.0).astype(np.int16)
    return pcm16.tobytes()

def make_streaming_wav_header(sample_rate: int = 24000) -> bytes:
    """Creates a standard 44-byte WAV header with streaming data size."""
    num_channels = 1
    bits_per_sample = 16
    byte_rate = sample_rate * num_channels * bits_per_sample // 8
    block_align = num_channels * bits_per_sample // 8
    data_size = 0x7FFFFFF0  # Max streaming size so clients start playing immediately
    return struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        data_size + 36,
        b"WAVE",
        b"fmt ",
        16,
        1,  # PCM format
        num_channels,
        sample_rate,
        byte_rate,
        block_align,
        bits_per_sample,
        b"data",
        data_size,
    )

app = FastAPI(title="TARS Voice & Memory Server")
histories = {}  # session name -> recent messages; "default" is the iPhone shortcut, "tars" the desk robot
history_lock = threading.Lock()

class Query(BaseModel):
    prompt: Optional[str] = None     # what the model is asked (text). Optional when "audio" or "say" is sent
    audio: Optional[str] = None      # base64 WAV of the user speaking; transcribed with Whisper
    image: Optional[str] = None      # base64 JPEG attached to this turn
    heard: Optional[str] = None      # what to keep as the user's message in history and memory, when it differs from "prompt"
    session: str = "default"
    emotions: Optional[list[str]] = None  # sent by the robot: the faces it can show. Switches /chat to the structured robot reply
    say: Optional[str] = None        # /ask only: speak exactly this text (no model, no history, no memory)
    format: str = "wav"              # /ask: "wav" (44-byte header, then PCM) or "pcm" (raw 24 kHz 16-bit mono)

class Forget(BaseModel):
    n: Union[int, str]               # 1-based number from GET /memory, or "all"

class Session(BaseModel):
    session: str = "default"

def history_of(session: str) -> list:
    return histories.setdefault(session, [])

def transcribe(wav_b64: str) -> str:
    try:
        wav = base64.b64decode(wav_b64)
    except Exception:
        raise HTTPException(status_code=422, detail="audio is not valid base64")
    try:
        with wave.open(io.BytesIO(wav), "rb") as w:
            rate, channels, width = w.getframerate(), w.getnchannels(), w.getsampwidth()
            frames = w.readframes(w.getnframes())
    except Exception:
        raise HTTPException(status_code=422, detail="audio must be a 16-bit PCM WAV")
    if width != 2:
        raise HTTPException(status_code=422, detail="audio must be a 16-bit PCM WAV")
    # Decode here instead of handing the bytes to faster-whisper (its PyAV path breaks with this PyAV version)
    samples = np.frombuffer(frames, dtype=np.int16).astype(np.float32) / 32768.0
    if channels > 1:
        samples = samples.reshape(-1, channels).mean(axis=1)
    if rate != 16000 and len(samples):
        target = int(len(samples) * 16000 / rate)
        samples = np.interp(np.linspace(0, len(samples) - 1, target), np.arange(len(samples)), samples).astype(np.float32)
    with stt_lock:
        segments, _ = whisper.transcribe(samples, beam_size=1, vad_filter=True, language="en", initial_prompt="Hey TARS.")
        return " ".join(seg.text.strip() for seg in segments).strip()

def list_memories() -> list:
    """(id, text) pairs, oldest first, numbered from 1 in the order GET /memory shows them."""
    res = memory_collection.get(include=["documents", "metadatas"])
    rows = []
    for mid, doc, meta in zip(res["ids"], res["documents"], res["metadatas"]):
        meta = meta or {}
        rows.append((meta.get("updated_at") or meta.get("created_at") or 0, mid, doc))
    rows.sort()
    return [(mid, doc) for _, mid, doc in rows]

SENTENCE_END = re.compile(r"([.!?]+(?:\s+|$))")

def split_sentences(text: str) -> list:
    parts = SENTENCE_END.split(text)
    out = []
    for k in range(0, len(parts), 2):
        piece = (parts[k] + (parts[k + 1] if k + 1 < len(parts) else "")).strip()
        if piece:
            out.append(piece)
    return out

@app.get("/health")
def health():
    return {
        "status": "online",
        "memories_stored": memory_collection.count(),
        "settings": load_settings(),
    }

def robot_chat(query: Query):
    """Structured turn for the desk robot: optional audio and image in, {heard, reply, emotion, look} out."""
    heard_user = query.prompt or ""
    if query.audio:
        heard_user = transcribe(query.audio)
        if not heard_user:
            print("[Robot]: nothing intelligible in the audio")
            return {"heard": "", "reply": "", "emotion": "neutral", "look": False,
                    "memories": memory_collection.count(), "settings": load_settings()}
    if not heard_user.strip():
        raise HTTPException(status_code=422, detail="nothing to answer: send prompt or audio")
    stored_user = (query.heard or heard_user).strip()

    emotions = query.emotions
    schema = {
        "type": "object",
        "properties": {
            "text": {"type": "string"},
            "emotion": {"type": "string", "enum": emotions},
            "look": {"type": "boolean"},
        },
        "required": ["text", "emotion", "look"],
    }
    with history_lock:
        recent = list(history_of(query.session))
    user_msg = {"role": "user", "content": heard_user}
    if query.image:
        user_msg["images"] = [base64.b64decode(query.image)]
    payload = build_payload(stored_user, recent + [user_msg], robot=True)

    res = ollama.chat(model=MODEL_NAME, messages=payload, format=schema, options={"num_predict": 200})
    try:
        out = json.loads(res["message"]["content"])
    except Exception:
        out = {"text": res["message"]["content"].strip(), "emotion": "neutral", "look": False}
    reply_text = str(out.get("text", "")).strip()
    emotion = out.get("emotion") if out.get("emotion") in emotions else "neutral"
    look = bool(out.get("look")) and not query.image  # a picture is already attached: answer from it

    print(f"[Robot {query.session}]: {stored_user}\n[TARS {emotion}{' LOOK' if look else ''}]: {reply_text}\n")
    if not look and reply_text:  # a "Scanning." filler is not a real turn: the follow-up with the picture is
        with history_lock:
            hist = history_of(query.session)
            hist.append({"role": "user", "content": stored_user})
            hist.append({"role": "assistant", "content": reply_text})
            del hist[:-MAX_RECENT_MESSAGES]
        update_memory_background(stored_user, reply_text)
    return {"heard": heard_user if query.audio else stored_user, "reply": reply_text, "emotion": emotion, "look": look,
            "memories": memory_collection.count(), "settings": load_settings()}

@app.post("/chat")
def chat_text(query: Query):
    """Text JSON endpoint with ChromaDB memory. With "emotions" (and optional audio/image) it is the desk robot's brain."""
    if query.emotions:
        return robot_chat(query)
    if not query.prompt:
        raise HTTPException(status_code=422, detail="prompt is required")
    with history_lock:
        hist = history_of(query.session)
        hist.append({"role": "user", "content": query.prompt})
        del hist[:-MAX_RECENT_MESSAGES]
        payload = build_payload(query.prompt, list(hist))

    res = ollama.chat(model=MODEL_NAME, messages=payload)
    reply_text = res["message"]["content"].strip()

    with history_lock:
        hist = history_of(query.session)
        hist.append({"role": "assistant", "content": reply_text})
        del hist[:-MAX_RECENT_MESSAGES]

    print(f"[Client -> /chat]: {query.prompt}\n[TARS]: {reply_text}\n")
    update_memory_background(query.prompt, reply_text)
    return {"reply": reply_text, "settings": load_settings()}

def pcm_stream(sentences: list, fmt: str):
    if fmt != "pcm":
        yield make_streaming_wav_header(SAMPLE_RATE)
    for sentence in sentences:
        yield synthesize_pcm16(sentence)

@app.post("/ask")
def ask_voice_stream(query: Query):
    """Streams Bill Irwin audio. With "say" it only speaks that text; otherwise it answers "prompt" sentence by sentence."""
    if query.say is not None:
        sentences = split_sentences(query.say)
        if not sentences:
            raise HTTPException(status_code=422, detail="say is empty")
        print(f"[Robot say]: {query.say}\n")
        return StreamingResponse(pcm_stream(sentences, query.format),
                                 media_type="audio/L16;rate=24000" if query.format == "pcm" else "audio/wav")
    if not query.prompt:
        raise HTTPException(status_code=422, detail="prompt is required")
    with history_lock:
        hist = history_of(query.session)
        hist.append({"role": "user", "content": query.prompt})
        del hist[:-MAX_RECENT_MESSAGES]
        payload = build_payload(query.prompt, list(hist))

    def audio_generator():
        yield make_streaming_wav_header(SAMPLE_RATE)

        buffer = ""
        full_reply = ""
        sentence_end = re.compile(r"([.!?]+(?:\s+|$))")

        stream = ollama.chat(model=MODEL_NAME, messages=payload, stream=True)
        for chunk in stream:
            token = chunk["message"]["content"]
            buffer += token
            full_reply += token

            parts = sentence_end.split(buffer)
            while len(parts) >= 3:
                sentence = (parts[0] + parts[1]).strip()
                if sentence:
                    yield synthesize_pcm16(sentence)
                parts = parts[2:]
            buffer = "".join(parts)

        if buffer.strip():
            yield synthesize_pcm16(buffer.strip())

        reply_clean = full_reply.strip()
        with history_lock:
            hist = history_of(query.session)
            hist.append({"role": "assistant", "content": reply_clean})
            del hist[:-MAX_RECENT_MESSAGES]

        print(f"[Client -> /ask]: {query.prompt}\n[TARS]: {reply_clean}\n")
        update_memory_background(query.prompt, reply_clean)

    return StreamingResponse(audio_generator(), media_type="audio/wav")

@app.get("/memory")
def memory_list():
    """The remembered facts, oldest first. The numbers are the ones /memory/forget uses."""
    facts = [doc for _, doc in list_memories()]
    return {"count": len(facts), "facts": facts}

@app.post("/memory/forget")
def memory_forget(body: Forget):
    rows = list_memories()
    if isinstance(body.n, str):
        if body.n != "all":
            raise HTTPException(status_code=422, detail='n must be a number or "all"')
        if rows:
            memory_collection.delete(ids=[mid for mid, _ in rows])
        return {"forgotten": len(rows), "count": 0}
    if not 1 <= body.n <= len(rows):
        raise HTTPException(status_code=404, detail="no such number")
    memory_collection.delete(ids=[rows[body.n - 1][0]])
    return {"forgotten": 1, "count": len(rows) - 1}

@app.post("/history/clear")
def history_clear(body: Session):
    with history_lock:
        histories.pop(body.session, None)
    return {"cleared": body.session}

if __name__ == "__main__":
    print(f"TARS API Server ready ({memory_collection.count()} vector memories loaded).")
    uvicorn.run(app, host="0.0.0.0", port=API_PORT)
