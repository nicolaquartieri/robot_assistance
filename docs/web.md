# Web control panel

TARS serves a web page on your home network. From a phone or computer you can change his face, talk to him, tune every setting, edit his persona and memory, read the log, take pictures and watch live video.

> **There is no password yet.** Anyone on your WiFi can open the page, see the camera and change settings. Do not forward ports 80 or 81 to the internet. Stop the server any time with `web off`.

## Setup (once)
1. Copy the three files in the project's `web/` folder to the SD card as `/tars/web/` (`index.html`, `app.js`, `style.css`). TARS creates the empty folder on first boot.
2. Flash the firmware and watch the boot log for the address:
   ```
   web: http://192.168.1.26/ (internal heap 97 KB -> 88 KB, largest block 43 KB)
   ```
   `/status` in Telegram and the `web` console command show it too.
3. Open that address in a browser on the same WiFi.

If the card or the files are missing, the address shows a small page that says so, and the API keeps working. To change the page, edit the files on the card from a computer and reload the browser. No reflash is needed.

## What the page does
| Tab | What you can do |
|---|---|
| **Control** | Click an emotion to show it on the OLED; play any chime; type a message and press **Say it** (speaks the text as is) or **Ask TARS** (goes through the AI). With **silent** ticked the answer appears on the page instead of the speaker, with the photo if TARS took one. Volume slider. |
| **Camera** | **Snapshot**, **Save to card**, **Start live video**. Resolution (VGA to UXGA), JPEG quality, flip and mirror. Gallery of saved photos with download and delete. |
| **Voice & wake** | Voice effect sliders (pitch, filters, ring, drive), speech model and voice, wake word cutoff, window, gain and on/off, with the best score and detection count. **Hear the voice** plays a test line. |
| **Persona & memory** | Edit the persona and save it, reset to the built-in one; see what TARS remembers and forget items; clear the conversation. |
| **Room & rules** | The BME680 readings and every automation rule with its current value, state, last firing and actions. Read-only: create rules by talking to TARS or with the `rule` console command ([rules.md](rules.md)). |
| **System** | **Brain** (Local TARS server or Cloud OpenRouter, server address, **Test the Mac**), chip temperature, heap, WiFi, SD, uptime and last reset reason; conversation turns, log options, UTC offset; **Save all settings to the card**; the log; **Stop web server**. |

Changes apply immediately. They are lost at reboot until you press **Save all settings to the card** (same as the `save` console command).

## Live video
- Starts a second server on port 81 that exists only while you watch, so it uses no memory the rest of the time. It stops when you press stop, close the tab, or after 10 minutes.
- One viewer at a time. Up to 8 frames per second, dropping to 2 while TARS is talking to the cloud so replies are not slowed down.
- Higher resolutions give a sharper picture but fewer frames per second. VGA is a good default for video.
- Asking TARS to look at something while the stream is running works; the stream pauses between frames for it.
- The sensor warms up while streaming. It powers down 30 s after the last frame.

## Stopping and starting
| How | Command |
|---|---|
| Console | `web off`, `web on`, `web` |
| Telegram | `/web off`, `/web on`, `/web` |
| Page | System tab, **Stop web server** |
| At boot | Hold the push-to-talk button while powering on to skip the server for that boot |
| Permanently | Untick **start at boot** on the System tab and **Save all settings**; or set `"web": {"enabled": false}` in `/tars/config.json` |

Stopping gives its memory back (the console prints the heap before and after). Build with `-DNO_WEB` to leave the web server out of the firmware entirely.

## Under the hood (for scripting)
The page uses a small JSON API under `/api`. Reads are plain GETs. Anything that changes something (POST, PUT, DELETE) must send the header `X-TARS: 1` and a JSON body, which stops other websites from driving TARS through your browser.

```bash
curl http://192.168.1.26/api/status
curl -X POST -H 'X-TARS: 1' -H 'Content-Type: application/json' -d '{"name":"smug"}' http://192.168.1.26/api/emotion
curl -X POST -H 'X-TARS: 1' -H 'Content-Type: application/json' -d '{"volume":0.25,"fx":{"pitch":0.85}}' http://192.168.1.26/api/settings
curl -o shot.jpg http://192.168.1.26/api/snapshot
```

| Endpoint | Method | Does |
|---|---|---|
| `/api/status` | GET | Uptime, WiFi, heap, state, models, SD, `env` (BME680 readings), `rules`, camera, wake score |
| `/api/rules` | GET | The automation rules with current value, fire count, last firing and actions |
| `/api/settings` | GET, POST | All tunable values; POST accepts any subset |
| `/api/save` | POST | Write settings to `/tars/config.json` |
| `/api/emotions`, `/api/emotion` | GET, POST `{name}` | List, set the face |
| `/api/chime` | POST `{name}` | Play a chime |
| `/api/say` | POST `{text}` | Speak the text |
| `/api/ask` | POST `{text, silent}` | Ask TARS; `/api/last` returns the answer, `/api/last/photo` its picture |
| `/api/persona` | GET, PUT `{text}` | Read or replace the persona; `/api/persona/reset` POST |
| `/api/memory`, `/api/memory/forget` | GET, POST `{n}` or `{"n":"all"}` | Facts; `/api/history/clear` POST |
| `/api/log?bytes=N` | GET | End of the log as text |
| `/api/snapshot`, `/api/snapshot/save` | GET, POST | One JPEG; save it to `/tars/photos/` |
| `/api/photos`, `/api/photo?name=` | GET; GET, DELETE | Gallery |
| `/api/stream/start`, `/api/stream/stop` | POST | Live video on port 81 (`/stream`) |
| `/api/web/stop` | POST | Stop the web server |
| `/api/brain/test` | POST | Check the TARS server on the Mac: `{ok, message}`. The backend and server address are the `brain` block of `/api/settings` (`backend` `local` or `cloud`, `local_url`) |

## Chip temperature
The System tab shows the ESP32-S3's internal temperature sensor (`chip_temp_c` in `/api/status`). It reads the chip itself, a few degrees above the room, and rises with WiFi, camera and video use. The same value is in the 5-minute `stats:` line of the log and in Telegram `/status`, so you can see how hot a long live-video session gets. The camera, amp and OLED have no sensors of their own.

## Notes and limits
- The server handles one request at a time, so a stuck browser tab can delay others by a couple of seconds.
- Plain HTTP: anyone sniffing your WiFi could see the traffic. A password is planned for later.
- The page works offline on the LAN (no external scripts or fonts).
