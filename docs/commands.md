# TARS command reference

Every way to control TARS besides talking to him: serial console commands, Telegram commands, the button and the wake word.

## 1. Serial console

Open the PlatformIO serial monitor (115200 baud), type a command and press Enter. Commands are case-sensitive and lowercase.
Typing an unknown command prints the full list.

### Face and sounds
| Command | What it does | Example |
|---|---|---|
| `emo list` | Lists the 17 emotions. | `emo list` |
| `emo <name>` | Shows an emotion on the OLED. | `emo smug` |
| `chord list` | Lists the chimes (hello, happy, question, sad, surprised, thinking, shutter, wake). | `chord list` |
| `chord <name>` | Plays one chime. | `chord shutter` |
| `tone` | 2 s test tone at a fixed audible level (ignores the volume setting). Use it to check the speaker. | `tone` |
| `vol <0-1>` | Speaker volume (default 0.15). | `vol 0.3` |

```
> emo scared
emotion -> scared
> vol 0.25
volume -> 0.25
```
Emotions: neutral, happy, sad, angry, curious, confused, thinking, sleepy, surprised, listening, laughing, love, wink, smug, skeptical, scared, scanning.

### Talking to TARS
| Command | What it does | Example |
|---|---|---|
| `ask <text>` | Sends text to the brain as if you had said it. TARS answers out loud. | `ask what is the capital of France?` |
| `say <text>` | Speaks the text directly through TTS. No LLM, no persona. Good for testing the voice. | `say Honesty setting ninety percent.` |
| `look [question]` | Asks TARS to use the camera. Default question is "What do you see?". | `look what am I holding?` |
| `snap` | Camera test: captures one JPEG and prints its size. Nothing is sent anywhere. | `snap` |
| `res [name]` | Shows or sets the camera resolution: `vga` (default), `svga`, `xga`, `sxga`, `uxga`. Applies from the next picture; `save` keeps it. | `res svga` |
| `listen` | Records one utterance without the button or wake word (stops after 1 s of silence, 8 s max) and sends it to TARS. | `listen` |
| `playback` | Plays back the last recording, to check what the mic heard. | `playback` |
| `mic on` / `mic off` | Live microphone level bar on the console. | `mic on` |

Example (the reply text will differ):
```
> ask tell me a joke
rx: 'ask tell me a joke'
...
heard: "tell me a joke"
TARS [smug]: I would, but my humor setting is only at seventy-five percent.
```

### Voice (TTS) and the TARS effect
| Command                          | What it does                                               | Example                                                  |
| -------------------------------- | ---------------------------------------------------------- | -------------------------------------------------------- |
| `ttsmodel <slug> [rate] [voice]` | Switches the TTS model at runtime. Rate defaults to 24000. | `ttsmodel google/gemini-3.8-flash-lite-tts 24000 Charon` |
| `llm [local\|cloud\|test\|url <u>]` | Chooses the brain: the TARS server on the Mac (`local`: hearing, thinking, memory and voice) or OpenRouter (`cloud`). With no argument it shows the current choice. `test` checks that the Mac answers. `url` changes the server address. See [local-brain.md](local-brain.md). | `llm cloud` |
| `fx`                             | Prints the effect settings.                                | `fx`                                                     |
| `fx on` / `fx off`               | Turns the on-device voice effect on or off (A/B test).     | `fx off`                                                 |
| `fx defaults`                    | Resets the effect to the values in `config.h`.             | `fx defaults`                                            |
| `fx pitch <0.6-1.3>`             | Playback speed: lower is deeper and slower.                | `fx pitch 0.85`                                          |
| `fx hp <20-1000>`                | High-pass in Hz (cuts rumble).                             | `fx hp 200`                                              |
| `fx lp <1000-11000>`             | Low-pass in Hz (lower = duller, more radio-like).          | `fx lp 3500`                                             |
| `fx ring <0-1>`                  | Metallic ring-modulation amount (0 = clean).               | `fx ring 0.3`                                            |
| `fx ringhz <10-500>`             | Ring-modulation frequency in Hz.                           | `fx ringhz 90`                                           |
| `fx drive <0.5-6>`               | Soft compression/saturation.                               | `fx drive 2.5`                                           |

Tuning loop: change one value, then `say hello Nico, honesty setting ninety percent`, repeat, then `save` to keep it.

### Wake word
| Command | What it does | Example |
|---|---|---|
| `wake` | Status: cutoff, window, gain, detections, inference time, best score since the last status, internal heap. | `wake` |
| `wake on` / `wake off` | Enables or pauses detection. | `wake off` |
| `wake cutoff <0-1>` | Detection threshold. Lower = more sensitive and more false triggers. | `wake cutoff 0.9` |
| `wake window <1-16>` | Number of model windows averaged. | `wake window 5` |
| `wake gain <0.5-60>` | Software gain on the wake path only. | `wake gain 12` |
| `wake debug on` / `wake debug off` | Prints the live probability while you speak. | `wake debug on` |

```
> wake
wake: on | cutoff 0.95 window 5 gain 8.0 | detections 3 | invokes 5321 (avg 3911 us, max 7321 us) | best avg since last status 245/255 | ...
```
If misses are common, try a lower cutoff or higher gain. If it triggers on noise, raise the cutoff.

### Sensors and rules
| Command | What it does | Example |
|---|---|---|
| `env` | Prints the last BME680 reading: temperature, humidity, pressure, gas resistance and its age. | `env` |
| `rule ...` | Lists, adds, enables, disables, tests and deletes automation rules. Full syntax in [rules.md](rules.md). | `rule add temperature > 28 do alert It is hot` |

### SD card, settings, memory and log
These need the SD card; without one they say so and do nothing. See [sd-card.md](sd-card.md).

| Command | What it does | Example |
|---|---|---|
| `save` | Writes the current volume, fx, wake, TTS, camera and web-start values to `/tars/config.json`, so they survive a reboot. | `save` |
| `sd` | Card status: free space, log settings, write errors. | `sd` |
| `log tail [bytes]` | Prints the end of the log (default 2000 bytes). `log` alone does the same. | `log tail 4000` |
| `log on` / `log off` | Keep or stop conversation text in the log (events are always logged). Use `save` to keep the choice. | `log off` |
| `memory` | Lists what TARS remembers. The memory lives on the Mac (ChromaDB), not on the card. | `memory` |
| `forget <n>` / `forget all` | Forgets one fact by its number, or all of them. | `forget 2` |
| `history clear` | Forgets the recent conversation. | `history clear` |
| `persona reload` | Re-reads `/tars/persona.txt` after you edit it; applies from the next request. | `persona reload` |
| `persona reset` | Overwrites `persona.txt` with the built-in persona (use after changing `persona.h`). | `persona reset` |

```
> memory
1. Nico likes black coffee.
2. Nico's sister is called Ana.
> forget 1
forgotten
```

### Web control panel
| Command | What it does | Example |
|---|---|---|
| `web` | Shows the address, or that it is off. | `web` |
| `web off` | Stops the web server and gives its memory back. | `web off` |
| `web on` | Starts it again. | `web on` |

Full guide: [web.md](web.md). Hold the push-to-talk button while powering on to skip the web server for that boot.

### General
| Command | What it does |
|---|---|
| `status` | WiFi, state, LLM and TTS models, free heap/PSRAM, history length. (Chip temperature and more: `/status` in Telegram, or the System tab of the web panel.) |

## 2. Telegram

Message the bot from the chat you put in `TELEGRAM_ALLOWED_CHAT_ID` (other chats are ignored). Plain text is a normal conversation:
TARS answers in the chat (face reacts, speaker stays silent). Setup is in [telegram.md](telegram.md).

| Command | What it does | Example |
|---|---|---|
| `/start`, `/help` | Lists the commands. | `/help` |
| `/status` | WiFi, chip temperature, uptime, memory, volume, remembered facts, SD card, web panel address. | `/status` |
| `/say <text>` | TARS speaks the text out loud at the desk. | `/say Dinner is ready.` |
| `/emo <name>` | Changes the face. `/emo list` shows the names. | `/emo wink` |
| `/volume [0-1]` | Shows or sets the speaker volume. | `/volume 0.3` |
| `/photo [question]` | TARS takes a picture and replies with it. A question focuses the answer. | `/photo is the window open?` |
| `/memory` | Lists what TARS remembers. | `/memory` |
| `/forget <n\|all>` | Forgets one fact or all. | `/forget all` |
| `/llm [local\|cloud\|test]` | Shows or switches the brain (the TARS server on the Mac, or OpenRouter); `test` checks the Mac. | `/llm cloud` |
| `/web [on\|off]` | Shows the web panel address, or stops or starts it. | `/web off` |

Other things you can send:
- **Text**: "How is the desk looking?" or "Send me a picture" (TARS looks and sends the photo with his comment).
- **A photo** (optionally with a caption): TARS describes it or answers the caption.
- Voice notes are not supported.

## 3. Button and wake word (no typing)
- **Button (D0)**: hold to record, release to send. Presses shorter than 0.3 s are ignored.
- **"Hey TARS"**: a short blip, then speak your question. Recording stops after about 1 s of silence (8 s max).
- Both work at any time except while TARS is thinking or speaking.
- Say "remember that ..." in any conversation to save a fact.

## 4. Quick recipes
```
# Make the voice deeper, keep it
fx pitch 0.85
say Testing the deeper voice.
save

# Wake word triggers too often
wake cutoff 0.97
save

# Wake word misses you
wake debug on
(say "Hey TARS" and watch the numbers)
wake gain 12
wake cutoff 0.9

# Sharper pictures
res xga
snap
save

# Turn the web panel off (and keep it off after a reboot)
web off
(untick "start at boot" on the System tab, then Save all settings; or edit /tars/config.json)

# Something broke last night
log tail 6000
```
# TARS command reference

Every way to control TARS besides talking to him: serial console commands, Telegram commands, the button and the wake word.

## 1. Serial console

Open the PlatformIO serial monitor (115200 baud), type a command and press Enter. Commands are case-sensitive and lowercase.
Typing an unknown command prints the full list.

### Face and sounds
| Command | What it does | Example |
|---|---|---|
| `emo list` | Lists the 17 emotions. | `emo list` |
| `emo <name>` | Shows an emotion on the OLED. | `emo smug` |
| `chord list` | Lists the chimes (hello, happy, question, sad, surprised, thinking, shutter, wake). | `chord list` |
| `chord <name>` | Plays one chime. | `chord shutter` |
| `tone` | 2 s test tone at a fixed audible level (ignores the volume setting). Use it to check the speaker. | `tone` |
| `vol <0-1>` | Speaker volume (default 0.15). | `vol 0.3` |

```
> emo scared
emotion -> scared
> vol 0.25
volume -> 0.25
```
Emotions: neutral, happy, sad, angry, curious, confused, thinking, sleepy, surprised, listening, laughing, love, wink, smug, skeptical, scared, scanning.

### Talking to TARS
| Command | What it does | Example |
|---|---|---|
| `ask <text>` | Sends text to the brain as if you had said it. TARS answers out loud. | `ask what is the capital of France?` |
| `say <text>` | Speaks the text directly through TTS. No LLM, no persona. Good for testing the voice. | `say Honesty setting ninety percent.` |
| `look [question]` | Asks TARS to use the camera. Default question is "What do you see?". | `look what am I holding?` |
| `snap` | Camera test: captures one JPEG and prints its size. Nothing is sent anywhere. | `snap` |
| `res [name]` | Shows or sets the camera resolution: `vga` (default), `svga`, `xga`, `sxga`, `uxga`. Applies from the next picture; `save` keeps it. | `res svga` |
| `listen` | Records one utterance without the button or wake word (stops after 1 s of silence, 8 s max) and sends it to TARS. | `listen` |
| `playback` | Plays back the last recording, to check what the mic heard. | `playback` |
| `mic on` / `mic off` | Live microphone level bar on the console. | `mic on` |

Example (the reply text will differ):
```
> ask tell me a joke
rx: 'ask tell me a joke'
...
heard: "tell me a joke"
TARS [smug]: I would, but my humor setting is only at seventy-five percent.
```

### Voice (TTS) and the TARS effect
| Command                          | What it does                                               | Example                                                  |
| -------------------------------- | ---------------------------------------------------------- | -------------------------------------------------------- |
| `ttsmodel <slug> [rate] [voice]` | Switches the TTS model at runtime. Rate defaults to 24000. | `ttsmodel google/gemini-3.8-flash-lite-tts 24000 Charon` |
| `llm [local\|cloud\|test\|url <u>]` | Chooses the brain: the TARS server on the Mac (`local`: hearing, thinking, memory and voice) or OpenRouter (`cloud`). With no argument it shows the current choice. `test` checks that the Mac answers. `url` changes the server address. See [local-brain.md](local-brain.md). | `llm cloud` |
| `fx`                             | Prints the effect settings.                                | `fx`                                                     |
| `fx on` / `fx off`               | Turns the on-device voice effect on or off (A/B test).     | `fx off`                                                 |
| `fx defaults`                    | Resets the effect to the values in `config.h`.             | `fx defaults`                                            |
| `fx pitch <0.6-1.3>`             | Playback speed: lower is deeper and slower.                | `fx pitch 0.85`                                          |
| `fx hp <20-1000>`                | High-pass in Hz (cuts rumble).                             | `fx hp 200`                                              |
| `fx lp <1000-11000>`             | Low-pass in Hz (lower = duller, more radio-like).          | `fx lp 3500`                                             |
| `fx ring <0-1>`                  | Metallic ring-modulation amount (0 = clean).               | `fx ring 0.3`                                            |
| `fx ringhz <10-500>`             | Ring-modulation frequency in Hz.                           | `fx ringhz 90`                                           |
| `fx drive <0.5-6>`               | Soft compression/saturation.                               | `fx drive 2.5`                                           |

Tuning loop: change one value, then `say hello Nico, honesty setting ninety percent`, repeat, then `save` to keep it.

### Wake word
| Command | What it does | Example |
|---|---|---|
| `wake` | Status: cutoff, window, gain, detections, inference time, best score since the last status, internal heap. | `wake` |
| `wake on` / `wake off` | Enables or pauses detection. | `wake off` |
| `wake cutoff <0-1>` | Detection threshold. Lower = more sensitive and more false triggers. | `wake cutoff 0.9` |
| `wake window <1-16>` | Number of model windows averaged. | `wake window 5` |
| `wake gain <0.5-60>` | Software gain on the wake path only. | `wake gain 12` |
| `wake debug on` / `wake debug off` | Prints the live probability while you speak. | `wake debug on` |

```
> wake
wake: on | cutoff 0.95 window 5 gain 8.0 | detections 3 | invokes 5321 (avg 3911 us, max 7321 us) | best avg since last status 245/255 | ...
```
If misses are common, try a lower cutoff or higher gain. If it triggers on noise, raise the cutoff.

### Sensors and rules
| Command | What it does | Example |
|---|---|---|
| `env` | Prints the last BME680 reading: temperature, humidity, pressure, gas resistance and its age. | `env` |
| `rule ...` | Lists, adds, enables, disables, tests and deletes automation rules. Full syntax in [rules.md](rules.md). | `rule add temperature > 28 do alert It is hot` |

### SD card, settings, memory and log
These need the SD card; without one they say so and do nothing. See [sd-card.md](sd-card.md).

| Command | What it does | Example |
|---|---|---|
| `save` | Writes the current volume, fx, wake, TTS, camera and web-start values to `/tars/config.json`, so they survive a reboot. | `save` |
| `sd` | Card status: free space, log settings, write errors. | `sd` |
| `log tail [bytes]` | Prints the end of the log (default 2000 bytes). `log` alone does the same. | `log tail 4000` |
| `log on` / `log off` | Keep or stop conversation text in the log (events are always logged). Use `save` to keep the choice. | `log off` |
| `memory` | Lists what TARS remembers. The memory lives on the Mac (ChromaDB), not on the card. | `memory` |
| `forget <n>` / `forget all` | Forgets one fact by its number, or all of them. | `forget 2` |
| `history clear` | Forgets the recent conversation. | `history clear` |
| `persona reload` | Re-reads `/tars/persona.txt` after you edit it; applies from the next request. | `persona reload` |
| `persona reset` | Overwrites `persona.txt` with the built-in persona (use after changing `persona.h`). | `persona reset` |

```
> memory
1. Nico likes black coffee.
2. Nico's sister is called Ana.
> forget 1
forgotten
```

### Web control panel
| Command | What it does | Example |
|---|---|---|
| `web` | Shows the address, or that it is off. | `web` |
| `web off` | Stops the web server and gives its memory back. | `web off` |
| `web on` | Starts it again. | `web on` |

Full guide: [web.md](web.md). Hold the push-to-talk button while powering on to skip the web server for that boot.

### General
| Command | What it does |
|---|---|
| `status` | WiFi, state, LLM and TTS models, free heap/PSRAM, history length. (Chip temperature and more: `/status` in Telegram, or the System tab of the web panel.) |

## 2. Telegram

Message the bot from the chat you put in `TELEGRAM_ALLOWED_CHAT_ID` (other chats are ignored). Plain text is a normal conversation:
TARS answers in the chat (face reacts, speaker stays silent). Setup is in [telegram.md](telegram.md).

| Command | What it does | Example |
|---|---|---|
| `/start`, `/help` | Lists the commands. | `/help` |
| `/status` | WiFi, chip temperature, uptime, memory, volume, remembered facts, SD card, web panel address. | `/status` |
| `/say <text>` | TARS speaks the text out loud at the desk. | `/say Dinner is ready.` |
| `/emo <name>` | Changes the face. `/emo list` shows the names. | `/emo wink` |
| `/volume [0-1]` | Shows or sets the speaker volume. | `/volume 0.3` |
| `/photo [question]` | TARS takes a picture and replies with it. A question focuses the answer. | `/photo is the window open?` |
| `/memory` | Lists what TARS remembers. | `/memory` |
| `/forget <n\|all>` | Forgets one fact or all. | `/forget all` |
| `/llm [local\|cloud\|test]` | Shows or switches the brain (the TARS server on the Mac, or OpenRouter); `test` checks the Mac. | `/llm cloud` |
| `/web [on\|off]` | Shows the web panel address, or stops or starts it. | `/web off` |

Other things you can send:
- **Text**: "How is the desk looking?" or "Send me a picture" (TARS looks and sends the photo with his comment).
- **A photo** (optionally with a caption): TARS describes it or answers the caption.
- Voice notes are not supported.

## 3. Button and wake word (no typing)
- **Button (D0)**: hold to record, release to send. Presses shorter than 0.3 s are ignored.
- **"Hey TARS"**: a short blip, then speak your question. Recording stops after about 1 s of silence (8 s max).
- Both work at any time except while TARS is thinking or speaking.
- Say "remember that ..." in any conversation to save a fact.

## 4. Quick recipes
```
# Make the voice deeper, keep it
fx pitch 0.85
say Testing the deeper voice.
save

# Wake word triggers too often
wake cutoff 0.97
save

# Wake word misses you
wake debug on
(say "Hey TARS" and watch the numbers)
wake gain 12
wake cutoff 0.9

# Sharper pictures
res xga
snap
save

# Turn the web panel off (and keep it off after a reboot)
web off
(untick "start at boot" on the System tab, then Save all settings; or edit /tars/config.json)

# Something broke last night
log tail 6000
```

`agenda` shows the calendar events the robot has cached for `event` rules.
