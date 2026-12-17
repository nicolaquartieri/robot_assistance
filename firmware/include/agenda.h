#pragma once
#include <Arduino.h>

// Agenda: today's and tomorrow's calendar events, fetched from the TARS server (GET /calendar/next) once early in the
// morning (first chance after 06:00), at boot when nothing is cached, or on `agenda refresh`. Every successful fetch is
// saved to /tars/agenda.json on the SD card, titles included, and loaded again at boot, so reminders survive reboots and
// a Mac that is off. The rule loop reminds about them ("event <= 10") with no model involved.
// Privacy: the titles are never put in the agent's snapshot or the web status, so they cannot reach OpenRouter.
namespace Agenda {
void begin();                                        // start the refresh task (needs the clock and the TARS server)
// Minutes until the next event that has not started yet. false = unknown (no calendar, no clock, nothing in the next day).
// `key` identifies that event (its start time), so a rule can tell one meeting from the next.
bool next(float& minutes, uint32_t& key);
String nextTitle();                                  // title of that event, "" if none
void command(const String& args);                    // serial `agenda` (show the cache) and `agenda refresh`
}
