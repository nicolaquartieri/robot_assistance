"""Tiny .env loader for the TARS server: KEY=value lines from a file next to the scripts (git-ignored, keep it mode 600).
A variable that is already set in the real environment wins over the file. No dependencies."""
import os

PATH = os.environ.get("TARS_ENV_FILE", os.path.join(os.path.dirname(os.path.abspath(__file__)), ".env"))


def load(path: str = PATH) -> bool:
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
    except OSError:
        return False
    for line in lines:
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, _, value = line.partition("=")
        key, value = key.strip().removeprefix("export ").strip(), value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
            value = value[1:-1]
        if key:
            os.environ.setdefault(key, value)
    return True
