#pragma once
#include <stdint.h>
#include <string.h>

// Order matters: the index is used for NAMES[] and the LLM's JSON enum is built from it.
enum class Emotion : uint8_t {
  Neutral, Happy, Sad, Angry, Curious, Confused,
  Thinking, Sleepy, Surprised, Listening,
  Laughing, Love, Wink, Smug, Skeptical, Scared,
  Scanning,  // camera in use: not selectable by the LLM
  Count
};

inline const char* emotionName(Emotion e) {
  static const char* const NAMES[] = {
      "neutral", "happy", "sad", "angry", "curious", "confused",
      "thinking", "sleepy", "surprised", "listening",
      "laughing", "love", "wink", "smug", "skeptical", "scared", "scanning"};
  return NAMES[static_cast<uint8_t>(e)];
}
