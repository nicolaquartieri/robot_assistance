#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

// The rule loop: small "when <sensor> <op> <value> ... do <actions>" rules that run on the robot itself, with no network
// and no model involved. Rules live on the SD card (/tars/rules.json) and survive reboots. They only drive the same
// whitelisted actions the agent already has (chimes, eyes, volume, photo to the SD card, speech, Telegram, log lines):
// there is no raw GPIO access.
namespace Rules {
void begin();                          // load /tars/rules.json and start the evaluation task (after Telegram::begin)
void command(const String& args);      // the serial `rule ...` command; prints to Serial
int count();
// The same operations for the agent's tools. `msg` is the text the model reads back: what was done, or why it failed.
bool createFromJson(JsonVariantConst args, String& msg);
bool removeRule(const String& nameOrNumber, String& msg);
bool setEnabled(const String& nameOrNumber, bool on, String& msg);
void listJson(JsonArray out);          // full state of every rule, for the web panel
String summary();                      // every rule in one line, or "no rules"
void snapshot(JsonArray out);          // one short line per rule, for the agent's sensor snapshot
}
