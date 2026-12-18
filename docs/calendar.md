# Google Calendar

TARS can answer questions about your Google Calendar ("what is my next meeting?", "am I free tomorrow afternoon?", "what do I have this week?") and add, move, rename or delete events after you confirm them out loud.

## Privacy model
- The calendar is read **only by the TARS server on your Mac**, which runs the local model. The robot never holds Google credentials.
- The cloud brain (OpenRouter) talks to OpenRouter directly and has no path to the calendar: with `llm cloud` the questions simply cannot be answered.
- An answer that used the calendar is kept out of the robot's conversation history (the history a cloud request would send) and out of the long-term memory on the Mac.
- Event titles can come from invitations other people wrote. After the calendar is read, the model gets no tools for the rest of that turn, so an invitation cannot make TARS act on the hardware.
- The model sees, per event: time, title (cut to 80 characters), location, a description of up to 800 characters (HTML converted to text, links shown as the host only), the organizer when it is someone else, and up to 8 attendees by name or email (you and rooms are left out). Both stay on your Mac and in the local model. The OAuth scope is `calendar.events`.
- Replies are spoken locally. If you use the Telegram chat, the answer text goes through Telegram like any other reply.

## Setup (once, on the Mac)
1. In Google Cloud Console create an OAuth client of type **Desktop app**, enable the Google Calendar API, and download the JSON as `credentials.json` into the server folder (it is git-ignored).
2. Install the libraries into the server's virtualenv: `pip install -r requirements.txt`.
3. Authorize your account (opens a browser; the app is in testing mode, so add yourself as a test user):
   ```bash
   python calendar_google.py auth
   python calendar_google.py today     # prints what the server sees
   ```
   This writes `token.json` (git-ignored, mode 600). Restart `tars_server.py`; its `/health` shows `"calendar": true`.

## Adding events
"Hey TARS, put a dentist appointment on Saturday at 3 in the afternoon" works in two steps:
1. TARS saves a **draft** (`propose_event`), checks your calendar for an overlap, and reads the title, day and time back asking whether to create it. Nothing is written to Google yet.
2. You answer. On a yes TARS calls `confirm_event`, which writes the event; on a no it calls `cancel_event` and you can correct it ("make it 4 o'clock").

What the server enforces, whatever the model says:
- `confirm_event` takes **no arguments**: it can only write the draft you heard read back, never something different.
- It is refused in the same turn as the proposal, so one sentence can never both propose and create. Your next message has to come first.
- A draft lives 5 minutes, per session (voice, Telegram and each other client have their own), and only one draft exists at a time.
- Defaults: 30 minutes long, no time means an **all-day** event, no attendees (so no invitation e-mails go out), in the calendar `TARS_WRITE_CALENDAR_ID` (default `primary`). A start in the past is refused.
- Titles of overlapping events are shown to the model as data; a turn that quotes them is treated as private like any calendar read (no tools afterwards, nothing stored in long-term memory).
- Only the local model has these tools. With `llm cloud` events cannot be created.
- After reading the calendar in a turn, the model cannot add an event in that same turn (no tools are offered then): say "add it" in your next sentence.

An event created for today shows up in the robot's reminders after its next agenda refresh (`agenda refresh` on the console).

### Turning it on
A token from the earlier read-only version keeps working for reading, and the add-event tools stay hidden until you grant the new scope:
```bash
cd server && rm token.json && python calendar_google.py auth
```
Restart the server; `/health` then shows `"calendar_write": true`. To go back to read-only, revoke access at myaccount.google.com/permissions and run `auth` after changing `SCOPES` in `calendar_google.py` to `calendar.readonly`.

## Changing and deleting events
"Move my dentist appointment to 4:30", "rename tomorrow's gym to swimming", "delete the dentist on Saturday". Same two steps as adding: `propose_change` saves a draft, TARS reads it back, and your next message decides (`confirm_event` or `cancel_event`).
- The model never handles event ids. It names the event by day and title words and the server finds it. If several events match, nothing is drafted and TARS asks which one.
- Only the events of `TARS_WRITE_CALENDAR_ID` that have not ended yet. Events with **other attendees** are refused (changing or deleting them could affect other people): use the Calendar app for those.
- You can change the title, day, start time, length and place. A new start time keeps the old length unless you give one. The description is never touched. All-day events can change title, place and day only.
- No notification e-mails are sent. For a recurring event only the one occurrence you named changes.
- The same safeguards apply: refused in the proposing turn, 5-minute expiry, local model only, and a turn that quotes event titles is private (no tools afterwards, nothing stored in long-term memory). Deleting is not undoable from TARS; Google keeps deleted events in the Calendar's trash for 30 days.

## Self-checks
TARS never reports a calendar write as done on the strength of the model's wording. After each confirmed action the server reads the result back from Google and compares it with what was requested: the stored title, start, end and place after a create or change, and that the event is really gone after a delete. A difference is reported to you as a failure and logged as `[verify] ... MISMATCH in start`. A turn in which the model claims a change without having called a calendar tool is rejected and the model is asked again.

## Settings (in the server's `.env` file or its environment)
| Variable | Default | Meaning |
|---|---|---|
| `TARS_TIMEZONE` | the Mac's time zone | IANA name such as `Europe/Madrid`; dates and times are computed and spoken in it |
| `TARS_CALENDAR_IDS` | `primary` | Comma-separated calendar ids to read |
| `TARS_WRITE_CALENDAR_ID` | `primary` | The calendar new events are created in |
| `TARS_GOOGLE_DIR` | the script's folder | Where `credentials.json` and `token.json` live |

## How it works
The server offers the model a `get_events(from_date, to_date, query)` tool next to `recall_memory`, only when `token.json` exists, plus `propose_event`, `confirm_event` and `cancel_event` when the token has the write scope. The server runs it itself and gives the model the events as text; results are cached for 60 seconds. Without a token the tool is not offered and TARS answers as before. Revoke access any time at myaccount.google.com/permissions and delete `token.json`.

## Reminders

The robot can remind you before meetings with the rule loop: the `event` rule source. It uses a second, small endpoint, `GET /calendar/next`, which returns the next timed events as times plus short titles. See [rules.md](rules.md#calendar-reminders-event-source).

## Descriptions

An event description is converted from HTML to plain text (up to 800 characters), with every link shown as `[link: host]`, for example `[link: zoom.us]`. The model is told to summarize the notes as a whole in a sentence or two, in its own words, and to mention a call or document by kind instead of reading the link out.
