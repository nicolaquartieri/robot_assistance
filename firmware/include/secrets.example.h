#pragma once
// Copy this file to secrets.h (git-ignored) and fill in your own values.
// Never commit secrets.h.
#define WIFI_SSID "your-wifi-name"
#define WIFI_PASSWORD "your-wifi-password"

// Only needed for the cloud brain (OpenRouter). The local brain on your own computer does not use it.
#define OPENROUTER_API_KEY "sk-or-v1-REPLACE_ME"

// Optional: Telegram remote chat. Create a bot with @BotFather, paste its token here.
// Send the bot any message once: the serial monitor prints your chat id, then put it below.
// #define TELEGRAM_BOT_TOKEN "123456:REPLACE_ME"
// #define TELEGRAM_ALLOWED_CHAT_ID 123456789LL
