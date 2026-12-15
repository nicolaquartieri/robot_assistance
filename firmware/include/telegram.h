#pragma once
#include <Arduino.h>

// Remote chat over the Telegram Bot API (ESP32 talks to api.telegram.org directly, no backend).
// Only the chat in TELEGRAM_ALLOWED_CHAT_ID (secrets.h) is served; everything else is ignored.
// Compiles to nothing when TELEGRAM_BOT_TOKEN is not defined in secrets.h.
namespace Telegram {
void begin();  // start the polling task (call after Brain::begin)
bool notify(const String& text);  // queue a proactive message to the allowed chat (alerts); false = Telegram is off or the outbox is full
}
