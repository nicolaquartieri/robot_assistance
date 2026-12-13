#pragma once
#include <ArduinoJson.h>
#include <Arduino.h>

// The robot's agent definition for the local brain: who it is (persona), what it can do (hardware tools) and what it
// senses (snapshot). The TARS server runs a stock model and only receives these with each request.
namespace Agent {
String system();                           // persona (SD persona.txt or compiled) + the agent rules
const char* toolsJson();                   // JSON array of the hardware tools, in Ollama/OpenAI function format
void snapshot(JsonObject out, const char* trigger);  // sensor and device state at the start of a turn

struct Outcome {
  bool ok = false;
  String result;                           // short text the model reads
  const uint8_t* jpg = nullptr;            // set by take_photo: the frame stays locked until Camera::release()
  size_t jpgLen = 0;
};
// Runs one tool on the hardware. Unknown tools and bad arguments fail with a message; nothing is ever executed
// that is not in the table in agent.cpp. `silent` = no chime (a remote chat is not talking to the room).
Outcome run(const String& name, JsonVariantConst args, bool silent);
}
