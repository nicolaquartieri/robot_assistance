#!/usr/bin/env python3
"""Install a microWakeWord model: python3 tools/use_wake_model.py path/to/hey_tars.json

Copies the .tflite named in the manifest to firmware/models/wake.tflite and updates WAKE_CUTOFF,
WAKE_WINDOW and WAKE_ARENA_BYTES in firmware/include/config.h to the manifest values."""
import json
import re
import shutil
import sys
from pathlib import Path

if len(sys.argv) != 2:
    sys.exit(__doc__)
manifest = Path(sys.argv[1])
m = json.loads(manifest.read_text())
micro = m["micro"]
src = manifest.parent / m["model"]
root = Path(__file__).resolve().parent.parent / "firmware"
shutil.copyfile(src, root / "models" / "wake.tflite")

cfg = root / "include" / "config.h"
text = cfg.read_text()
for name, value, fmt in (
    ("WAKE_CUTOFF", micro["probability_cutoff"], "{:.2f}f"),
    ("WAKE_WINDOW", micro["sliding_window_size"], "{}"),
    ("WAKE_ARENA_BYTES", micro["tensor_arena_size"], "{}"),
):
    text, n = re.subn(rf"(constexpr \w+ {name} = )[^;]+;", lambda mo: mo.group(1) + fmt.format(value) + ";", text)
    if n != 1:
        sys.exit(f"could not update {name} in {cfg}")
cfg.write_text(text)
print(f"installed '{m['wake_word']}' ({src.stat().st_size // 1024} KB): cutoff {micro['probability_cutoff']}, "
      f"window {micro['sliding_window_size']}, arena {micro['tensor_arena_size']} B. Rebuild and flash.")
