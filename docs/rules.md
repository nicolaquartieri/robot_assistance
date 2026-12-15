# Rules: the robot's own automation loop

TARS has two loops that work together:

| Loop | Runs | Needs | Does |
|---|---|---|---|
| **Rule loop** | on the robot, twice a second | nothing: no WiFi, no Mac, no model | Checks sensors against your rules and runs their actions |
| **AI loop** | when you talk to TARS (voice, text, Telegram) | the Mac server | Understands you, answers, and can create or change rules for you |

You ask for a rule once ("warn me if the room goes above 28 degrees"). The AI loop writes it down. From then on the rule loop handles it by itself, so alerts still work when the Mac is asleep.

## Rule anatomy
```
when <source> <op> <value> [between HH:MM HH:MM] [for N seconds]  then  <up to 3 actions>   (cooldown M seconds)
```

| Part | Meaning |
|---|---|
| source | `temperature` (C), `humidity` (%), `pressure` (hPa), `gas` (kOhm, raw), `mic` (level %), `rssi` (WiFi dBm), `heap` (free KB), `button` (`pressed` / `released`) |
| op | `>` `<` `>=` `<=` `==` `!=` |
| `for N` | The condition must hold N seconds before the rule fires. Filters short spikes. |
| `between` | Optional daily window; it may wrap past midnight (`22:00 06:00`). Needs the clock (NTP). Without it the rule never fires. |
| `cool M` | Minimum seconds between two firings. Default 60. |
| hysteresis | Built in: once true, the condition stays true until the value is about 2 % past the threshold (or `hyst <h>`), so a value hovering at the threshold does not flap. |

A rule fires **once per episode**. The condition has to clear before it can fire again.

## Actions
| Action | Does |
|---|---|
| `alert <text>` | Speaks the text **and** sends it to Telegram. The default for warnings. |
| `say <text>` | Speaks the text. If TARS cannot speak (busy, WiFi down, the Mac TTS unreachable) it sends the text to Telegram instead. |
| `telegram <text>` | Telegram message only. |
| `chime <name>` | Plays a chime (`chord list`). |
| `emo <name>` | Shows an emotion on the face. |
| `volume <0-100>` | Sets the volume. |
| `photo` | Saves a picture to `/tars/photos/` on the card. |
| `log <text>` | Writes a line to the log. |

Spoken text uses the Mac's voice. There are no cached audio clips: when the Mac is off, the Telegram message is the alert. Rules have no raw GPIO access.

## Creating rules
**By talking** (needs the Mac): "Warn me if the temperature goes above 28 degrees." TARS calls `create_rule`, the robot checks and saves it, and TARS tells you what will trigger it. You can also ask "what rules do you have?", "delete the warm rule" or "turn off the humid rule".

**From the serial console:**
```
> rule add name=humid humidity > 70 for 30 cool 600 do chime surprised | alert Humidity is above 70 percent
rule humid added: humidity > 70.0 for 30 s, cooldown 600 s
```

| Command | Does |
|---|---|
| `rule list` | Every rule with its current value, fire count and last firing |
| `rule sources` | The sources and their current readings |
| `rule add [name=<n>] <source> <op> <value> [hyst <h>] [between HH:MM HH:MM] [for <s>] [cool <s>] do <action> [\| <action> ...]` | Create a rule (max 16, 3 actions each) |
| `rule on <n\|name>` / `rule off <n\|name>` | Enable or disable |
| `rule del <n\|name>` / `rule clear` | Delete one or all |
| `rule test <n\|name>` | Run the actions now, without waiting for the condition |

## Where rules live
`/tars/rules.json` on the SD card (see [sd-card.md](sd-card.md)). Without a card rules work until the next reboot. The file is plain JSON, but edit it with the robot off: invalid entries are skipped at boot with a message in the log.

## Seeing them
The web panel's **Room & rules** tab shows the sensor readings and each rule's state, last firing and actions (read-only). `GET /api/rules` and the `rules` block of `/api/status` return the same data. Every firing is written to the log as `rule <name> fired: ...`.

## Notes and limits
- **Gas** is a raw resistance, not an air-quality score. It settles 20 to 30 minutes after boot, so a gas threshold created earlier may be off. TARS warns about this when you add one.
- A spoken alert waits for no one: if TARS is in the middle of a conversation, the text goes to Telegram instead.
- Telegram keeps up to 4 pending messages; use `cool` to avoid bursts.
