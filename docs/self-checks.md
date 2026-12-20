# Self-checks

A feature never reports success because a call returned or because the model said so. After the action it reads the real state back, compares it with what was requested and reports a mismatch as a failure. Every check logs a `verify:` line (robot) or `[verify]` line (server).

| Feature | What is compared | On a mismatch |
|---|---|---|
| Calendar create / change | Google's stored title, start, end and place against the request | TARS says it failed |
| Calendar delete | the event is really gone (404 or cancelled) | TARS says it failed |
| Calendar, model claims a change without a tool call | no calendar tool ran in the turn | the answer is rejected, the model is asked again |
| Gmail draft | after creating it, the draft is read back from Gmail: it is in Drafts, not SENT, same recipients, subject and text (and the same conversation for a reply) | TARS says it failed and tells you to check Gmail Drafts |
| Gmail list / read | the numbered list remembered equals the one shown; the message Gmail returns is the one asked for | TARS says the inbox could not be read |
| Photo saved to the SD card | the file on the card has the same length and checksum | the tool fails: "could not be written to the SD card" |
| Rules (add, delete, on/off) | `/tars/rules.json` on the card matches what was just written | the rule works now, but the answer carries a WARNING that it will not survive a reboot |
| Agenda | the cached list on the card matches the one kept in RAM; events sent vs kept | logged as `NOT saved` / `list is full` |
| Settings file (`save`, web "Save") | `/tars/config.json` on the card matches what was written | `save` prints "NOT saved"; the web panel gets an error |
| Persona (web edit, reset, first-run copy) | `/tars/persona.txt` on the card matches the text | the web edit or reset reports an error and the old persona stays active |
| Web "save photo" | the JPEG on the card matches | the web panel gets an error |
| Chat history | `/tars/history.json` is read back after the answer has been spoken, so it never delays a reply | logged as `verify: ... MISMATCH` |
| Volume | the volume the audio code really holds | the tool fails and reports the real value |
| Voice effect | `Audio::fxGet().on` after the change | the tool fails and reports the real state |
| Wake word | `Wake::enabled()` after the change | reports the real state |
| Server memory | the fact is read back from the vector store | `[Vector memory NOT stored]`; errors are logged, no longer swallowed |
| Server settings (Humor, Honesty, Discretion) | the file is re-read after saving | `[Settings NOT saved]` |

How the SD check works: `Store::replace()` only queues a write. `Store::replaceTracked()` remembers its length and checksum, and `Store::verify()` waits for the writer, reads the file back and compares (see `storage.h`). Code that holds a lock verifies after releasing it, so the verification never blocks other tasks.

Every SD write that tells the user "saved" is now verified this way. Remaining plain `Store::replace()` calls are none for user data; only log lines use the async path on purpose.
