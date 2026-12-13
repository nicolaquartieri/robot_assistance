"""Re-embeds every stored memory with the current embedding model (TARS_EMBED_MODEL, default nomic-embed-text).

Run it once after changing the embedding model, with tars_server.py stopped:
    .venv/bin/python reindex_memory.py
A copy of the database is kept next to it as <dir>.bak-<timestamp> first.
"""
import os, shutil, time
import chromadb
import ollama

CHROMA_DIR = os.environ.get("TARS_CHROMA_DIR", "tars_chroma_db")
EMBED_MODEL = os.environ.get("TARS_EMBED_MODEL", "nomic-embed-text")

backup = f"{CHROMA_DIR}.bak-{int(time.time())}"
shutil.copytree(CHROMA_DIR, backup)
print(f"backup: {backup}")

client = chromadb.PersistentClient(path=CHROMA_DIR)
old = client.get_collection("tars_long_term_memory")
rows = old.get(include=["documents", "metadatas"])
print(f"{len(rows['ids'])} memories to re-embed with {EMBED_MODEL}")

vectors = ollama.embed(model=EMBED_MODEL, input=rows["documents"])["embeddings"] if rows["ids"] else []
client.delete_collection("tars_long_term_memory")
new = client.create_collection(name="tars_long_term_memory", metadata={"hnsw:space": "cosine"})
if rows["ids"]:
    new.add(ids=rows["ids"], embeddings=vectors, documents=rows["documents"],
            metadatas=[m or {"created_at": time.time()} for m in rows["metadatas"]])
print(f"done: {new.count()} memories, {len(vectors[0]) if vectors else 0} dimensions")
