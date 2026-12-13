#pragma once
#include <Arduino.h>
#include "emotion.h"

namespace Eyes {
void begin();                       // init display, start render task
void set(Emotion e);                // thread-safe, applied by render task
bool parse(const String& name, Emotion& out);
const char* name(Emotion e);
}
