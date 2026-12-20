"""Gmail for the TARS server: lists and reads mail, and, after an explicit spoken confirmation, saves a DRAFT.

TARS can never send an e-mail. The only write is "create one draft in the Drafts folder"; you read it in Gmail and press Send yourself.
(The compose scope Google offers technically includes sending, so this file simply contains no send call; tests/docs check that.)

Runs on the Mac only, and only the local model can reach it (the cloud brain talks to OpenRouter directly and has no path here).
Mail is private data: whatever a turn reads from Gmail never enters long-term memory and never reaches the history that a cloud brain would see.

One-time setup (personal Google account; the Gmail API must be enabled in the same Google Cloud project as the Calendar one):
    python gmail_google.py auth
Files, next to this script unless TARS_GOOGLE_DIR says otherwise (git-ignored, keep them private):
    credentials.json     the same OAuth client the calendar uses
    token_gmail.json     written by `auth`; refreshes itself (separate from the calendar's token.json)
Scopes: gmail.readonly (list and read) and gmail.compose (create the draft).

What the model sees: for a list, sender, subject, date and Gmail's snippet. The text of ONE email only when the user asks to read that one
(plain text, links shortened, quoted replies cut, at most BODY_CHARS characters, no attachments). It never sees message ids.
Writing is two-step like the calendar: propose_email() only saves a draft in memory, confirm_email() creates it in Gmail and is refused in the
same turn as the proposal. After creating it the draft is read back from Gmail and compared with what the user approved.
Check what it sees:  python gmail_google.py inbox   |   python gmail_google.py inbox "from:someone is:unread"
"""
import base64
import html
import os
import re
import sys
import threading
import time
from email.message import EmailMessage
from email.utils import getaddresses, parseaddr, formatdate
from typing import Optional

import envfile
envfile.load()
import calendar_google as gcal   # clock, time zone and the HTML-to-text helper are shared

SCOPES = ["https://www.googleapis.com/auth/gmail.readonly", "https://www.googleapis.com/auth/gmail.compose"]
COMPOSE_SCOPES = {"https://www.googleapis.com/auth/gmail.compose", "https://www.googleapis.com/auth/gmail.modify", "https://mail.google.com/"}
BASE = os.environ.get("TARS_GOOGLE_DIR", os.path.dirname(os.path.abspath(__file__)))
CREDENTIALS = os.path.join(BASE, "credentials.json")
TOKEN = os.path.join(BASE, "token_gmail.json")
DEFAULT_QUERY = "in:inbox"
MAX_RESULTS = 8
DEFAULT_RESULTS = 5
SNIPPET_CHARS = 110
SUBJECT_CHARS = 90
BODY_CHARS = 1500
MAX_RECIPIENTS = 5
MAX_DRAFT_BODY = 4000
DRAFT_TTL_S = 300
LIST_TTL_S = 1800

_lock = threading.Lock()
_service = None
_warned = False
_writable = False
_drafts: dict = {}      # session -> the draft waiting for the user's yes
_last: dict = {}        # session -> the numbered list shown last (the model refers to numbers, never ids)
_state_lock = threading.Lock()
_ADDR_RE = re.compile(r"^[A-Za-z0-9._%+'\-]+@[A-Za-z0-9\-]+(\.[A-Za-z0-9\-]+)*\.[A-Za-z]{2,}$")


def configured() -> bool:
    return os.path.exists(TOKEN)


def _write_token(creds):
    fd = os.open(TOKEN, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        f.write(creds.to_json())


def _build_service():
    global _warned, _writable
    if not os.path.exists(TOKEN):
        if not _warned:
            _warned = True
            print("[gmail] disabled: no token_gmail.json yet (run: python gmail_google.py auth)")
        return None
    try:
        from google.auth.transport.requests import Request
        from google.oauth2.credentials import Credentials
        from googleapiclient.discovery import build
    except ImportError:
        if not _warned:
            _warned = True
            print("[gmail] disabled: pip install google-api-python-client google-auth-oauthlib")
        return None
    creds = Credentials.from_authorized_user_file(TOKEN)
    _writable = bool(COMPOSE_SCOPES & set(creds.scopes or []))
    if not creds.valid:
        if creds.expired and creds.refresh_token:
            creds.refresh(Request())
            _write_token(creds)
        else:
            print("[gmail] token_gmail.json is no longer valid: run python gmail_google.py auth again")
            return None
    return build("gmail", "v1", credentials=creds, cache_discovery=False)


def service():
    global _service
    with _lock:
        if _service is None:
            try:
                _service = _build_service()
            except Exception as e:
                print(f"[gmail] could not start: {type(e).__name__}: {e}")
                return None
        return _service


def available() -> bool:
    return configured() and service() is not None


def writable() -> bool:
    """True when drafts can be created (the token carries the compose scope)."""
    return available() and _writable


# ----------------------------------------------------------------------------------------------------------------- reading
def _header(msg: dict, name: str) -> str:
    for h in (msg.get("payload") or {}).get("headers", []):
        if h.get("name", "").lower() == name.lower():
            return h.get("value", "")
    return ""


def _line(text: str, limit: int) -> str:
    """Mail text is written by strangers: one short plain line, no control characters."""
    t = re.sub(r"[\x00-\x1f\x7f]+", " ", html.unescape(text or ""))
    t = re.sub(r"\s+", " ", t).strip()
    return t[:limit] + ("..." if len(t) > limit else "")


def _sender(msg: dict) -> str:
    name, addr = parseaddr(_header(msg, "From"))
    return _line(name or addr or "unknown sender", 40)


def _when(msg: dict) -> str:
    try:
        from datetime import datetime
        ms = int(msg.get("internalDate", "0"))
        d = datetime.fromtimestamp(ms / 1000, gcal.timezone())
        n = gcal.now()
        if d.date() == n.date():
            return f"today {d:%H:%M}"
        if (n.date() - d.date()).days == 1:
            return f"yesterday {d:%H:%M}"
        return f"{d:%a %d %b}" if (n.date() - d.date()).days < 7 else f"{d:%d %b %Y}"
    except Exception:
        return "unknown date"


def _remember_list(session: str, items: list):
    with _state_lock:
        _last[session] = {"expires": time.time() + LIST_TTL_S, "items": items}


def _item(session: str, number) -> Optional[dict]:
    try:
        n = int(number)
    except (TypeError, ValueError):
        return None
    with _state_lock:
        cur = _last.get(session)
        if not cur or cur["expires"] < time.time() or not 1 <= n <= len(cur["items"]):
            return None
        return cur["items"][n - 1]


def list_mail(session: str, query: str = "", max_results: int = DEFAULT_RESULTS) -> str:
    """A numbered list: sender, subject, when, snippet. The numbers stay valid for read_mail / a reply for LIST_TTL_S."""
    svc = service()
    q = _line(query, 200) or DEFAULT_QUERY
    try:
        n = max(1, min(int(max_results or DEFAULT_RESULTS), MAX_RESULTS))
    except (TypeError, ValueError):
        n = DEFAULT_RESULTS
    res = svc.users().messages().list(userId="me", q=q, maxResults=n).execute()
    refs = res.get("messages", [])
    if not refs:
        _remember_list(session, [])
        return f"No e-mail matches '{q}'."
    items, lines = [], []
    for r in refs:
        m = svc.users().messages().get(userId="me", id=r["id"], format="metadata",
                                       metadataHeaders=["From", "Subject", "Message-ID", "Reply-To"]).execute()
        items.append({"id": m["id"], "threadId": m.get("threadId", ""), "from": _header(m, "Reply-To") or _header(m, "From"),
                      "subject": _header(m, "Subject"), "message_id": _header(m, "Message-ID")})
        flag = "unread, " if "UNREAD" in m.get("labelIds", []) else ""
        lines.append(f"{len(items)}. {_sender(m)}: \"{_line(_header(m, 'Subject') or '(no subject)', SUBJECT_CHARS)}\" ({flag}{_when(m)}) - {_line(m.get('snippet', ''), SNIPPET_CHARS)}")
    # Self-check: the numbered list that was remembered is exactly the list that was shown
    if len(items) != len(lines) or len(items) != len(refs):
        print(f"[verify] mail list: MISMATCH {len(refs)} found, {len(items)} remembered, {len(lines)} shown")
        return "FAILED: the mail list could not be built consistently. Tell the user the inbox could not be read right now."
    _remember_list(session, items)
    print(f"[verify] mail list: {len(items)} message(s) shown and remembered for query {q!r}")
    return f"E-mail matching '{q}' (newest first; refer to them by number):\n" + "\n".join(lines)


def _decode(data: str) -> str:
    return base64.urlsafe_b64decode(data + "=" * (-len(data) % 4)).decode("utf-8", "replace")


def _parts(payload: dict, mime: str) -> list:
    out = []
    if payload.get("mimeType") == mime and (payload.get("body") or {}).get("data"):
        out.append(_decode(payload["body"]["data"]))
    for p in payload.get("parts", []) or []:
        out.extend(_parts(p, mime))
    return out


def _body_text(msg: dict) -> str:
    payload = msg.get("payload") or {}
    plain = "\n".join(_parts(payload, "text/plain")).strip()
    if plain:
        text = re.sub(r"https?://\S+", lambda m: f"[link: {gcal._domain(m.group(0))}]", plain)
    else:
        text = gcal._plain("\n".join(_parts(payload, "text/html")), 100000)
    lines = []
    for ln in text.splitlines():
        if re.match(r"^\s*(On .{5,120} wrote:|-{2,}\s*Original Message|From:\s.+)$", ln) or ln.lstrip().startswith(">"):
            break   # the quoted earlier messages add nothing and cost tokens
        lines.append(ln)
    return _line("\n".join(lines), BODY_CHARS)


def read_mail(session: str, number) -> str:
    it = _item(session, number)
    if not it:
        return "No such number: list the e-mail first (get_mail), then ask for one by its number."
    svc = service()
    m = svc.users().messages().get(userId="me", id=it["id"], format="full").execute()
    if m.get("id") != it["id"]:
        print(f"[verify] mail read: MISMATCH asked {it['id']}, Gmail returned {m.get('id')}")
        return "FAILED: Gmail returned a different message than the one asked for. Tell the user it could not be read."
    body = _body_text(m) or "(no readable text; it may be only an image or an attachment)"
    atts = [p.get("filename") for p in (m.get("payload") or {}).get("parts", []) or [] if p.get("filename")]
    print(f"[verify] mail read: message {number} -> {len(body)} chars, {len(atts)} attachment(s) not shown")
    return (f"E-mail {number} from {_sender(m)}, subject \"{_line(_header(m, 'Subject'), SUBJECT_CHARS)}\", {_when(m)}"
            + (f", with {len(atts)} attachment(s) you cannot see" if atts else "") + f":\n{body}")


# ----------------------------------------------------------------------------------------------------------------- drafting
def _addresses(raw: str) -> Optional[list]:
    """Bare addresses only, validated; None when anything looks wrong (a typo in a recipient is worse than asking again)."""
    if re.search(r"[\r\n\x00]", raw or ""):
        return None
    found = [a.strip() for _, a in getaddresses([raw or ""]) if a.strip()]
    if not found or len(found) > MAX_RECIPIENTS or not all(_ADDR_RE.match(a) for a in found):
        return None
    return [a.lower() for a in found]


def propose_email(session: str, turn: str, args: dict) -> tuple:
    """Saves ONE draft in memory (nothing reaches Gmail). Returns (text for the model, touched_private_data)."""
    subject = _line(str(args.get("subject") or ""), 200)
    body = str(args.get("body") or "").replace("\r", "").strip()
    reply_to = args.get("reply_to_number")
    thread = None
    touched = False
    if reply_to not in (None, "", 0):
        it = _item(session, reply_to)
        if not it:
            return "Cannot reply: that number is not in the last list. List the e-mail first, then ask again.", False
        to = _addresses(it["from"])
        if not to:
            return "Cannot reply: the original sender's address could not be read. Tell the user.", True
        thread = it
        touched = True
        if not subject:
            s = it["subject"] or ""
            subject = _line(s if re.match(r"(?i)^re:", s) else f"Re: {s}", 200)
    else:
        to = _addresses(str(args.get("to") or ""))
        if not to:
            return ("No valid e-mail address. Ask the user for the recipient's full address (a name alone is not enough), "
                    "and have them spell it if it is unusual."), False
    if not subject:
        return "The subject is missing: ask the user for it (or offer one).", touched
    if not body:
        return "The text of the e-mail is missing: ask the user what it should say.", touched
    if len(body) > MAX_DRAFT_BODY:
        return f"The e-mail is longer than {MAX_DRAFT_BODY} characters: make it shorter.", touched
    with _state_lock:
        _drafts[session] = {"turn": turn, "to": to, "subject": subject, "body": body, "thread": thread, "expires": time.time() + DRAFT_TTL_S}
    return (f"Draft saved, NOT done yet: e-mail to {', '.join(to)}, subject \"{subject}\", text: \"{_line(body, 300)}\". "
            "Read the recipient, subject and the gist of the text back to the user in one or two sentences and ask them to confirm. "
            "It will only be saved in Gmail Drafts: the user sends it themselves. Do not say it is done. When they answer in their next message, "
            "call confirm_email for a yes or cancel_email for a no."), touched


def _normalize(text: str) -> str:
    return re.sub(r"\s+", " ", (text or "").replace("\r", "")).strip()


def _mismatch(stored: dict, want: dict) -> list:
    """Compare the draft as Gmail holds it with what the user approved. Returns a list of differences."""
    bad = []
    if "DRAFT" not in (stored.get("labelIds") or []):
        bad.append("it is not in Drafts")
    if "SENT" in (stored.get("labelIds") or []):
        bad.append("it is marked as SENT")
    if sorted(a.lower() for _, a in getaddresses([_header(stored, "To")])) != sorted(want["to"]):
        bad.append(f"recipient is {_header(stored, 'To')!r}")
    if _normalize(_header(stored, "Subject")) != _normalize(want["subject"]):
        bad.append(f"subject is {_header(stored, 'Subject')!r}")
    got = _normalize("\n".join(_parts(stored.get("payload") or {}, "text/plain")))
    if got != _normalize(want["body"]):
        bad.append("the text differs")
    if want["thread"] and stored.get("threadId") != want["thread"]["threadId"]:
        bad.append("it is not in the original conversation")
    return bad


def confirm_email(session: str, turn: str) -> tuple:
    """Creates the draft in Gmail (never sends), reads it back and compares. Returns (text, touched_private_data)."""
    with _state_lock:
        d = _drafts.get(session)
        if not d or d["expires"] < time.time():
            _drafts.pop(session, None)
            return "There is no draft waiting (it may have expired). Nothing was saved. Ask the user to repeat the e-mail.", False
        if d["turn"] == turn:
            return "REFUSED: the draft was made in this same turn. Read it back to the user and wait for their answer in their next message.", False
        _drafts.pop(session, None)
    msg = EmailMessage()
    msg["To"] = ", ".join(d["to"])
    msg["Subject"] = d["subject"]
    msg["Date"] = formatdate(localtime=True)
    if d["thread"] and d["thread"].get("message_id"):
        msg["In-Reply-To"] = d["thread"]["message_id"]
        msg["References"] = d["thread"]["message_id"]
    msg.set_content(d["body"])
    raw = base64.urlsafe_b64encode(msg.as_bytes()).decode()
    body = {"message": {"raw": raw}}
    if d["thread"] and d["thread"].get("threadId"):
        body["message"]["threadId"] = d["thread"]["threadId"]
    try:
        svc = service()
        created = svc.users().drafts().create(userId="me", body=body).execute()
        stored = svc.users().drafts().get(userId="me", id=created["id"], format="full").execute().get("message", {})
    except Exception as e:
        print(f"[verify] email draft: FAILED {type(e).__name__}: {e}")
        return "FAILED: the draft could not be saved in Gmail" + (" (the token may need `python gmail_google.py auth` again)" if "403" in str(e) else "") + ". Tell the user nothing was saved.", True
    bad = _mismatch(stored, d)
    if bad:
        print(f"[verify] email draft: MISMATCH {'; '.join(bad)}")
        return "FAILED: the draft was created but Gmail holds something different from what the user approved (" + "; ".join(bad) + "). Tell the user to check or delete it in Gmail Drafts.", True
    print(f"[verify] email draft: in Drafts for {', '.join(d['to'])}, recipients, subject and text match what was approved")
    return (f"Saved in Gmail Drafts for {', '.join(d['to'])} (checked: recipient, subject and text match). It has NOT been sent: "
            "tell the user to open Gmail Drafts to review and send it."), True


def pending_summary(session: str) -> str:
    with _state_lock:
        d = _drafts.get(session)
        if not d or d["expires"] < time.time():
            return ""
    return f"e-mail to {', '.join(d['to'])}, subject \"{d['subject']}\", text: \"{_line(d['body'], 200)}\""


def cancel_email(session: str) -> str:
    with _state_lock:
        had = _drafts.pop(session, None)
    return "The e-mail draft was discarded; nothing was saved." if had else "There was no e-mail draft waiting; nothing was saved."


def _auth():
    from google_auth_oauthlib.flow import InstalledAppFlow
    if not os.path.exists(CREDENTIALS):
        sys.exit(f"credentials.json not found in {BASE}")
    flow = InstalledAppFlow.from_client_secrets_file(CREDENTIALS, SCOPES)
    creds = flow.run_local_server(port=0, prompt="consent")
    _write_token(creds)
    print(f"token saved to {TOKEN} (read mail, create drafts; TARS has no code that sends)")


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "auth":
        _auth()
    elif cmd == "inbox":
        print(list_mail("cli", " ".join(sys.argv[2:])))
    else:
        print(__doc__)
