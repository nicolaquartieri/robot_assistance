# Telegram remote chat

TARS polls the Telegram Bot API directly from the ESP32 (no backend). Text sent to the bot goes through the
same brain as voice (shared 6-turn history); the reply comes back as a Telegram message, the desk speaker
stays silent and the face still reacts.

## Setup
1. In Telegram, talk to **@BotFather**, `/newbot`, copy the token.
2. Add to `firmware/include/secrets.h` (git-ignored):
   ```c
   #define TELEGRAM_BOT_TOKEN "123456:ABC..."
   ```
3. Flash, then send the bot any message. The bot answers with your chat id (also printed on the serial monitor).
4. Add `#define TELEGRAM_ALLOWED_CHAT_ID 123456789LL` to `secrets.h` and flash again. Only that chat is served;
   messages from other chats are ignored (logged on serial).

## Commands
| Command | Effect |
|---|---|
| plain text | chat with TARS, reply in the chat |
| `/say <text>` | TARS speaks the text at the desk |
| `/emo <name>` / `/emo list` | change the face |
| `/volume <0-1>` | speaker volume |
| `/photo [question]` | TARS takes a picture and replies with it (the question focuses the answer) |
| `/memory` | what TARS remembers (kept on the Mac) |
| `/forget <n\|all>` | forget one fact or everything |
| `/llm [local\|cloud\|test]` | which brain answers: the TARS server on the Mac or OpenRouter; `test` checks the Mac |
| `/web [on\|off]` | web control panel: show its address, stop or start it |
| `/status` | state, WiFi, chip temperature, uptime, memory, volume, SD card, web panel |

You can also send a photo (with an optional caption) and TARS describes it. Asking "send me a picture" in plain text also returns the camera picture. See [commands.md](commands.md) for examples.

Messages arriving while TARS is busy stay queued on Telegram and are handled right after.
Settings: `TELEGRAM_POLL_TIMEOUT_S` and `TELEGRAM_SHOW_EMOTION` in `config.h`.
