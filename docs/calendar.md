# Google Calendar (read only)

TARS can answer questions about your Google Calendar: "what is my next meeting?", "am I free tomorrow afternoon?", "what do I have this week?". It cannot add, change or delete events.

## Privacy model
- The calendar is read **only by the TARS server on your Mac**, which runs the local model. The robot never holds Google credentials.
- The cloud brain (OpenRouter) talks to OpenRouter directly and has no path to the calendar: with `llm cloud` the questions simply cannot be answered.
- An answer that used the calendar is kept out of the robot's conversation history (the history a cloud request would send) and out of the long-term memory on the Mac.
- Event titles can come from invitations other people wrote. After the calendar is read, the model gets no tools for the rest of that turn, so an invitation cannot make TARS act on the hardware.
- The model sees, per event: time, title (cut to 80 characters), location, a description of up to 800 characters (HTML converted to text, links shown as the host only), the organizer when it is someone else, and up to 8 attendees by name or email (you and rooms are left out). Both stay on your Mac and in the local model. The OAuth scope is `calendar.readonly`.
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

## Settings (in the server's `.env` file or its environment)
| Variable | Default | Meaning |
|---|---|---|
| `TARS_TIMEZONE` | the Mac's time zone | IANA name such as `Europe/Madrid`; dates and times are computed and spoken in it |
| `TARS_CALENDAR_IDS` | `primary` | Comma-separated calendar ids to read |
| `TARS_GOOGLE_DIR` | the script's folder | Where `credentials.json` and `token.json` live |

## How it works
The server offers the model a `get_events(from_date, to_date, query)` tool next to `recall_memory`, only when `token.json` exists. The server runs it itself and gives the model the events as text; results are cached for 60 seconds. Without a token the tool is not offered and TARS answers as before. Revoke access any time at myaccount.google.com/permissions and delete `token.json`.

## Reminders

The robot can remind you before meetings with the rule loop: the `event` rule source. It uses a second, small endpoint, `GET /calendar/next`, which returns the next timed events as times plus short titles. See [rules.md](rules.md#calendar-reminders-event-source).

## Descriptions

An event description is converted from HTML to plain text (up to 800 characters), with every link shown as `[link: host]`, for example `[link: zoom.us]`. The model is told to summarize the notes as a whole in a sentence or two, in its own words, and to mention a call or document by kind instead of reading the link out.
