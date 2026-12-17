"""Read-only Google Calendar for the TARS server.

Runs on the Mac only: the robot never sees Google credentials, and the model that can read the calendar is the local one
(the cloud brain talks to OpenRouter directly and has no path to this module).

One-time setup (opens a browser for your consent, personal Google account):
    python calendar_google.py auth
Files, next to this script unless TARS_GOOGLE_DIR says otherwise (both are git-ignored, keep them private):
    credentials.json   the OAuth client you downloaded from Google Cloud Console (Desktop app)
    token.json         written by `auth`; refreshes itself
Only the calendar.readonly scope is requested, so nothing here can create, change or delete an event.
The model sees, per event: time, title, location, a shortened description, the organizer and up to MAX_ATTENDEES attendees.
Check what it sees:  python calendar_google.py today   |   python calendar_google.py week
"""
import os
import html
import re
import sys
import threading
import time
from datetime import date, datetime, timedelta, tzinfo
from typing import Optional

import envfile
envfile.load()

SCOPES = ["https://www.googleapis.com/auth/calendar.readonly"]
BASE = os.environ.get("TARS_GOOGLE_DIR", os.path.dirname(os.path.abspath(__file__)))
CREDENTIALS = os.path.join(BASE, "credentials.json")
TOKEN = os.path.join(BASE, "token.json")
CALENDAR_IDS = [c.strip() for c in os.environ.get("TARS_CALENDAR_IDS", "primary").split(",") if c.strip()]  # "primary,family@group.calendar.google.com"
MAX_EVENTS = 25
MAX_ATTENDEES = 8
DESCRIPTION_CHARS = 800
MAX_DAYS = 31
CACHE_S = 60

_lock = threading.Lock()
_service = None
_warned = False
_cache: dict = {}


def timezone() -> tzinfo:
    """TARS_TIMEZONE (an IANA name such as Europe/Madrid) or the Mac's own zone."""
    name = os.environ.get("TARS_TIMEZONE")
    if name:
        try:
            from zoneinfo import ZoneInfo
            return ZoneInfo(name)
        except Exception:
            print(f"[calendar] unknown TARS_TIMEZONE {name!r}, using the system zone")
    return datetime.now().astimezone().tzinfo


def now() -> datetime:
    return datetime.now(timezone())


def configured() -> bool:
    return os.path.exists(TOKEN)


def _build_service():
    global _warned
    if not os.path.exists(TOKEN):
        if not _warned:
            _warned = True
            print("[calendar] disabled: no token.json yet (run: python calendar_google.py auth)")
        return None
    try:
        from google.auth.transport.requests import Request
        from google.oauth2.credentials import Credentials
        from googleapiclient.discovery import build
    except ImportError:
        if not _warned:
            _warned = True
            print("[calendar] disabled: pip install google-api-python-client google-auth-oauthlib")
        return None
    creds = Credentials.from_authorized_user_file(TOKEN, SCOPES)
    if not creds.valid:
        if creds.expired and creds.refresh_token:
            creds.refresh(Request())
            _write_token(creds)
        else:
            print("[calendar] token.json is no longer valid: run python calendar_google.py auth again")
            return None
    return build("calendar", "v3", credentials=creds, cache_discovery=False)


def _write_token(creds):
    fd = os.open(TOKEN, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        f.write(creds.to_json())


def service():
    global _service
    with _lock:
        if _service is None:
            _service = _build_service()
        return _service


def available() -> bool:
    """True when the calendar tool can be offered to the model."""
    return configured() and service() is not None


def _clean(text: Optional[str], limit: int = 80) -> str:
    """Event text comes from invitations anyone can send: one short plain line, never longer."""
    t = re.sub(r"\s+", " ", text or "").strip()
    return t[:limit] + ("..." if len(t) > limit else "")


def _domain(url: str) -> str:
    host = re.sub(r"^https?://", "", url).split("/")[0].split("?")[0].lower()
    return host[4:] if host.startswith("www.") else host


def _plain(text: Optional[str], limit: int) -> str:
    """Description text for the model to summarize: the HTML is turned into plain text (line breaks and list items become
    separators, entities decoded) and every link becomes "[link: host]", which still says what kind of link it is (a Zoom
    or Meet call, a document, a ticket) without spending the model's context on a long URL."""
    t = re.sub(r"(?is)<(script|style)\b.*?</\1>", " ", text or "")
    t = re.sub(r'(?is)<a\s[^>]*?href=["\']([^"\']+)["\'][^>]*>(.*?)</a>',
               lambda m: f"{re.sub(r'<[^>]+>', '', m.group(2)).strip()} [link: {_domain(m.group(1))}]", t)
    t = re.sub(r"(?i)<\s*(br|/p|/div|/li|/tr|/h\d)\s*/?>", " | ", t)
    t = re.sub(r"<[^>]+>", " ", t)
    t = html.unescape(t)
    t = re.sub(r"https?://\S+", lambda m: f"[link: {_domain(m.group(0))}]", t)
    t = re.sub(r"(\s*\|\s*)+", " | ", re.sub(r"\s+", " ", t)).strip(" |")
    return _clean(t, limit)


def _people(e: dict) -> str:
    """'with Ana, Bob (+2 more)' (everyone but you), and 'organized by Carla' when someone else organized it."""
    names = []
    for a in e.get("attendees", []):
        if a.get("self") or a.get("resource"):
            continue
        n = _clean(a.get("displayName") or a.get("email"), 40)
        if n:
            names.append(n)
    parts = []
    if names:
        parts.append("with " + ", ".join(names[:MAX_ATTENDEES]) + (f" (+{len(names) - MAX_ATTENDEES} more)" if len(names) > MAX_ATTENDEES else ""))
    org = e.get("organizer") or {}
    if org and not org.get("self"):
        who = _clean(org.get("displayName") or org.get("email"), 40)
        if who:
            parts.append(f"organized by {who}")
    return "; ".join(parts)


def _parse_day(s: str, default: Optional[date] = None) -> date:
    s = (s or "").strip()
    if not s and default:
        return default
    return date.fromisoformat(s[:10])


def _fetch(start: datetime, end: datetime, query: str) -> list:
    svc = service()
    if svc is None:
        raise RuntimeError("the calendar is not set up")
    events = []
    for cal in CALENDAR_IDS:
        page = svc.events().list(calendarId=cal, timeMin=start.isoformat(), timeMax=end.isoformat(), singleEvents=True,
                                 orderBy="startTime", maxResults=MAX_EVENTS, q=query or None).execute()
        for e in page.get("items", []):
            if e.get("status") == "cancelled":
                continue
            events.append(e)
    return events


def _when(e: dict, tz: tzinfo):
    """(sort key, all_day, start, end) in the user's zone."""
    s, en = e["start"], e["end"]
    if "dateTime" in s:
        a = datetime.fromisoformat(s["dateTime"]).astimezone(tz)
        b = datetime.fromisoformat(en["dateTime"]).astimezone(tz)
        return a, False, a, b
    a = datetime.combine(date.fromisoformat(s["date"]), datetime.min.time(), tz)
    b = datetime.combine(date.fromisoformat(en["date"]), datetime.min.time(), tz)
    return a, True, a, b


def events_text(from_date: str, to_date: str = "", query: str = "") -> str:
    """The answer the model reads: events grouped by day, in the user's time zone. Raises on a bad date or an API error."""
    tz = timezone()
    today = now().date()
    d0 = _parse_day(from_date, today)
    d1 = _parse_day(to_date, d0)
    if d1 < d0:
        d0, d1 = d1, d0
    if (d1 - d0).days >= MAX_DAYS:
        d1 = d0 + timedelta(days=MAX_DAYS - 1)
    query = _clean(query, 60)
    key = (d0, d1, query.lower())
    hit = _cache.get(key)
    if hit and time.time() - hit[0] < CACHE_S:
        return hit[1]

    start = datetime.combine(d0, datetime.min.time(), tz)
    end = datetime.combine(d1 + timedelta(days=1), datetime.min.time(), tz)
    rows = sorted((_when(e, tz) + (e,) for e in _fetch(start, end, query)), key=lambda r: r[0])
    n = now()
    out, truncated = [], False
    by_day: dict = {}
    for _, all_day, a, b, e in rows[:MAX_EVENTS]:
        title = _clean(e.get("summary")) or "(no title)"
        where = _clean(e.get("location"), 50)
        if all_day:
            span = "all day"
        else:
            span = f"{a:%H:%M}-{b:%H:%M}"
            if b <= n:
                span += " (already over)"
            elif a <= n:
                span += " (happening now)"
        extra = [x for x in (_people(e), ("notes: " + _plain(e.get("description"), DESCRIPTION_CHARS)) if e.get("description") else "") if x.strip(" :")]
        by_day.setdefault(a.date(), []).append(f"{span} {title}" + (f" at {where}" if where else "") + (f" [{'; '.join(extra)}]" if extra else ""))
    truncated = len(rows) > MAX_EVENTS
    span_txt = f"{d0:%A %Y-%m-%d}" + (f" to {d1:%A %Y-%m-%d}" if d1 != d0 else "")
    if not by_day:
        text = f"No events {span_txt}" + (f" matching {query!r}" if query else "") + "."
    else:
        out = [f"Events {span_txt} ({tz}, now {n:%A %Y-%m-%d %H:%M}):"]
        for d in sorted(by_day):
            out.append(f"- {d:%A %Y-%m-%d}: " + "; ".join(by_day[d]))
        if truncated:
            out.append(f"(only the first {MAX_EVENTS} are shown)")
        text = "\n".join(out)
    _cache[key] = (time.time(), text)
    return text


def upcoming(hours: int = 24, limit: int = 5) -> list:
    """Timed events that start from now on, soonest first, as {"start": epoch, "end": epoch, "title": str}.
    For the robot's reminders (GET /calendar/next): all-day events are left out, they have no moment to remind about."""
    hours = max(1, min(int(hours), 72))
    limit = max(1, min(int(limit), 10))
    key = ("upcoming", hours, limit)
    hit = _cache.get(key)
    if hit and time.time() - hit[0] < CACHE_S:
        return hit[1]
    tz = timezone()
    n = now()
    rows = [_when(e, tz) + (e,) for e in _fetch(n, n + timedelta(hours=hours), "")]
    out = [{"start": int(a.timestamp()), "end": int(b.timestamp()), "title": _clean(e.get("summary"), 60) or "(no title)"}
           for _, all_day, a, b, e in sorted(rows, key=lambda r: r[0]) if not all_day and a >= n][:limit]
    _cache[key] = (time.time(), out)
    return out


def clock_line() -> str:
    n = now()
    return f"Today is {n:%A %Y-%m-%d}, the time is {n:%H:%M} ({n.tzinfo})."


def _auth():
    from google_auth_oauthlib.flow import InstalledAppFlow
    if not os.path.exists(CREDENTIALS):
        sys.exit(f"credentials.json not found in {BASE}")
    flow = InstalledAppFlow.from_client_secrets_file(CREDENTIALS, SCOPES)
    creds = flow.run_local_server(port=0, prompt="consent")
    _write_token(creds)
    print(f"token saved to {TOKEN} (read-only calendar access)")


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "auth":
        _auth()
    elif cmd in ("today", "week"):
        d = now().date()
        print(events_text(d.isoformat(), (d + timedelta(days=6 if cmd == "week" else 0)).isoformat()))
    else:
        print(__doc__)
