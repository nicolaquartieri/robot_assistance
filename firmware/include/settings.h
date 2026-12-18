#pragma once
#include <Arduino.h>

// Tuning values, persona text and remembered facts that live on the SD card (all optional: without a card TARS uses
// the compiled defaults). Secrets (WiFi, API keys) are deliberately NOT stored here.
namespace Settings {
void load();                          // /tars/config.json -> applied to audio, wake word, TTS, log; written with defaults if missing
bool save();                          // current runtime values -> /tars/config.json; true only once the card holds exactly that

const char* persona();                // active persona text: /tars/persona.txt if present, else the compiled default
bool reloadPersona();                 // re-read persona.txt (created from the compiled default if absent); takes effect on the next request
bool resetPersona();                  // overwrite persona.txt with the compiled default
void applyPending();                  // brain task: swaps a reloaded persona in between requests
}
