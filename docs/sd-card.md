# SD card: settings, persona, history, log, photos and web page

A FAT32 microSD card in the Sense board's slot (CS 21, SCK 7, MISO 8, MOSI 9) gives TARS persistent storage. It is optional:
without a card TARS prints `SD: no usable card` once and runs on its compiled defaults. Card writes are asynchronous, so a slow
card never delays audio, the eyes or the wake word.

Format the card as FAT32. A card reused from another device may need a full (not quick) reformat if it fails to mount.
Remove power before taking the card out.

## Files in `/tars/`
| File | What it is |
|---|---|
| `config.json` | Tuning: volume, voice effect, wake word, TTS voice, history length, UTC offset, log settings, camera (resolution, quality, flip, mirror) and whether the web panel starts at boot. Written with the defaults on first boot. **No secrets**: WiFi and API keys stay in `secrets.h`. |
| `persona.txt` | The system prompt. Created from the built-in persona on first boot; edit it, then type `persona reload`. |
| `rules.json` | The automation rules (see [rules.md](rules.md)). Written when a rule is created, changed or deleted. |
| `history.json` | The last few turns of conversation, so a reboot doesn't wipe the context. |
| `log.txt`, `log.1.txt` | Rolling log, rotated at 512 KB. |
| `photos/` | Pictures saved from the web page (`YYYYMMDD_HHMMSS_<resolution>.jpg`). |
| `web/` | The web control panel files (`index.html`, `app.js`, `style.css`), see [web.md](web.md). |

You can edit `config.json` and `persona.txt` on a computer and put the card back; changes apply at the next boot (or `persona reload`).

## Console commands
```
save                    write the current volume / fx / wake / TTS / camera / web values to config.json
sd                      card status, log settings, write errors
log tail [bytes]        print the end of the log
log on | log off        keep or stop conversation text in the log (events are always logged); `save` to keep it
memory                  list remembered facts (they live on the Mac)
forget <n|all>          forget one fact or everything
history clear           forget the recent conversation
persona reload|reset    re-read persona.txt / restore the built-in persona into it
```
Typical tuning loop: `fx pitch 0.85`, say something, `wake cutoff 0.9`, then `save`.
Telegram: `/memory`, `/forget <n|all>`, and `/status` shows the card. The web panel ([web.md](web.md)) edits the same files from a browser and lists `/tars/photos/`.

## Remembering things
Long-term memory is **not** on the card: the TARS server on the Mac keeps it (ChromaDB) and picks the facts that fit each question.
Say "remember that my sister is called Ana" and the server stores it. See [local-brain.md](local-brain.md). In cloud mode there is no long-term memory.
If you update the built-in persona in `include/persona.h`, run `persona reset` so `persona.txt` picks the change up.

## Log
Lines are timestamped from NTP (UTC plus `tz_offset_min`), or by uptime before WiFi is up. It records: each boot with the **reset
reason** (task watchdog, brown-out, crash, power-on), conversations, LLM/TTS/Telegram/camera errors with HTTP codes, TTS timings,
wake-word detections, web panel start/stop and live-video events, and a heap/PSRAM/chip-temperature line every 5 minutes. Conversation text is stored on the card: use `log off` (and `save`)
if you don't want that.

## Notes
- The SD driver and writer task use a few KB of internal RAM. Check `wake` or `sd` after flashing; TLS needs the remaining heap.
- Without a card the web panel still runs (settings and camera work), but shows only a fallback page, and photos cannot be saved.
- A pulled or failing card is handled: writes are dropped and counted (`sd`), everything else keeps working until reboot.

- `/tars/agenda.json`: the cached calendar events (start, end, title) used by `event` rules, rewritten after every fetch. It holds meeting titles, so keep the card private. Delete it to forget them.
