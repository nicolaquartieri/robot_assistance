# Gmail

TARS can look at your inbox and write e-mail **drafts**. It cannot send: there is no send tool and no send call anywhere in `server/gmail_google.py`. You review the draft in Gmail and press Send yourself.

It runs on the Mac only and only the local model (Gemma) can use it. The OpenRouter fallback never reaches Gmail. Whatever a turn reads from Gmail is private for that turn: it is not stored in long-term memory, the short-term history keeps only a placeholder, and no other tool is offered after e-mail text has been read (so an e-mail cannot steer the robot).

## What you can say

- "Any new e-mail?" / "Did Anna write to me?" gives a numbered list of sender, subject, time and snippet.
- "Read the second one." gives the text of that one e-mail (links shortened, quoted replies cut, 1500 characters at most, no attachments).
- "Reply to the first one saying noon works." or "Write an e-mail to anna@example.com about the invoice." TARS reads the recipient, subject and gist back. On your **yes in the next message** it saves the draft in Gmail Drafts. Names alone are not enough for a new e-mail: TARS asks for the full address.

## Turning it on

1. In the Google Cloud project you already use for the calendar, enable the **Gmail API** (APIs & Services, Library). If the OAuth consent screen is in testing mode, your account must be a test user.
2. From `server/`:
   ```bash
   .venv/bin/python gmail_google.py auth
   ```
   The browser asks for `gmail.readonly` and `gmail.compose`. The token goes to `server/token_gmail.json` (git-ignored, separate from the calendar's `token.json`).
3. Check what the model will see, then restart the server:
   ```bash
   .venv/bin/python gmail_google.py inbox
   ```
   `/health` shows `"gmail": true` and `"gmail_drafts": true`.

If you grant only the read scope, drafting is not offered and TARS says it cannot write e-mail.

## Self-checks

- Creating a draft: Gmail's copy is read back and compared with what you approved (in Drafts, not SENT, same recipients, subject, text, same conversation for a reply). A mismatch is reported as FAILED. Logged as `[verify] email draft: ...`.
- Lists: the numbers remembered equal the lines shown; reading checks that Gmail returned the message asked for.
- The model cannot claim a draft without a tool: the same "claimed a change without calling a tool" guard as the calendar applies.
- Drafts need a confirmation from a later turn, expire after 5 minutes, and reject recipients that are not plain valid addresses (no Cc/Bcc, at most 5 recipients).

## Limits

Only the inbox search you ask for is read (8 messages at most per list). Attachments, images and other mailboxes are not read. Spoken e-mail addresses are error-prone: the draft always repeats the address so you can correct it.
