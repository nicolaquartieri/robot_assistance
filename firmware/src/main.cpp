#include <Arduino.h>
#include "config.h"
#include "eyes_controller.h"
#include "env.h"
#include "agenda.h"
#include "audio_out.h"
#include "mic_in.h"
#include "brain.h"
#include "camera.h"
#include "rules.h"
#include "telegram.h"
#include "wakeword.h"
#include "settings.h"
#include "storage.h"
#include "web.h"

static void printEmotions() {
  Serial.print("emotions:");
  for (uint8_t i = 0; i < static_cast<uint8_t>(Emotion::Count); i++) {
    Serial.print(' ');
    Serial.print(Eyes::name(static_cast<Emotion>(i)));
  }
  Serial.println();
}

static uint32_t lastActivity = 0;
static bool asleep = false;

static void wake() {
  lastActivity = millis();
  if (asleep) { asleep = false; Eyes::set(Emotion::Neutral); }
}

void robotWake() { wake(); }  // for the Telegram task

static void handleCommand(String line) {
  line.trim();
  if (line.isEmpty()) return;
  wake();
  Serial.printf("rx: '%s'\n", line.c_str());
  if (line == "env") {
    Env::Reading e;
    if (Env::get(e)) Serial.printf("env: %.1f C, %.1f %%RH, %.1f hPa, gas %.1f kOhm (%u s ago)\n", e.temperatureC, e.humidityPct, e.pressureHpa, e.gasKohm, (unsigned)((millis() - e.atMs) / 1000));
    else Serial.println(Env::ready() ? "env: first measurement not done yet" : "env: no BME680 found");
  } else if (line == "emo list") {
    printEmotions();
  } else if (line.startsWith("emo ")) {
    Emotion e;
    if (Eyes::parse(line.substring(4), e)) {
      Eyes::set(e);
      Serial.printf("emotion -> %s\n", Eyes::name(e));
    } else {
      Serial.println("unknown emotion, try: emo list");
    }
  } else if (line == "chord list") {
    Serial.print("chords:");
    for (uint8_t i = 0; i < static_cast<uint8_t>(Chord::Count); i++) {
      Serial.print(' ');
      Serial.print(Audio::name(static_cast<Chord>(i)));
    }
    Serial.println();
  } else if (line.startsWith("chord ")) {
    Chord c;
    if (Audio::parse(line.substring(6), c)) {
      Audio::play(c);
      Serial.printf("chord -> %s\n", Audio::name(c));
    } else {
      Serial.println("unknown chord, try: chord list");
    }
  } else if (line == "agenda" || line.startsWith("agenda ")) {
    Agenda::command(line.length() > 6 ? line.substring(7) : String());
  } else if (line == "rule" || line.startsWith("rule ")) {
    Rules::command(line.length() > 4 ? line.substring(5) : String());
  } else if (line == "tone") {
    Audio::toneRequest();
  } else if (line == "listen") {
    if (Brain::busy()) {
      Serial.println("brain busy");
    } else if (Mic::startRecording()) {
      Eyes::set(Emotion::Listening);
      Brain::prewarm();
      Serial.println("listening... speak now (stops after 1 s of silence)");
    } else {
      Serial.println("mic busy or unavailable");
    }
  } else if (line == "playback") {
    size_t n;
    const int16_t* pcm = Mic::lastRecording(n);
    if (n) Audio::playPcm(pcm, n, Mic::SAMPLE_RATE);
    else Serial.println("nothing recorded yet: type listen first");
  } else if (line.startsWith("ask ")) {
    Brain::askText(line.substring(4));
  } else if (line == "res" || line.startsWith("res ")) {
    if (line.length() > 4 && !Camera::setResolution(line.substring(4))) Serial.printf("unknown resolution, try: %s\n", Camera::resolutionNames());
    else Camera::printStatus();
  } else if (line == "snap") {
    const uint8_t* jpg;
    size_t len;
    if (Camera::capture(jpg, len)) {
      Serial.printf("snap ok: %u bytes JPEG\n", (unsigned)len);
      Camera::release();
    }
  } else if (line == "look" || line.startsWith("look ")) {
    Brain::askText(line.length() > 5 ? line.substring(5) : String("What do you see?"));
  } else if (line.startsWith("say ")) {
    Brain::say(line.substring(4));
  } else if (line.startsWith("ttsmodel ")) {
    String arg = line.substring(9);  // <slug> [rate] [voice]
    int sp = arg.indexOf(' ');
    String slug = sp < 0 ? arg : arg.substring(0, sp);
    String rest = sp < 0 ? "" : arg.substring(sp + 1);
    rest.trim();
    int sp2 = rest.indexOf(' ');
    uint32_t rate = rest.isEmpty() ? 24000 : (sp2 < 0 ? rest : rest.substring(0, sp2)).toInt();
    Brain::setTts(slug, rate, sp2 < 0 ? "" : rest.substring(sp2 + 1));
  } else if (line == "fx" || line.startsWith("fx ")) {
    if (!Audio::fxCommand(line.length() > 2 ? line.substring(3) : String())) Serial.println("usage: fx [on|off|defaults|pitch|hp|lp|ring|ringhz|drive <value>]");
  } else if (line == "wake" || line.startsWith("wake ")) {
    String a = line.length() > 4 ? line.substring(5) : String();
    a.trim();
    if (a == "on" || a == "off") Wake::setEnabled(a == "on");
    else if (a.startsWith("cutoff ")) Wake::setCutoff(a.substring(7).toFloat());
    else if (a.startsWith("window ")) Wake::setWindow(a.substring(7).toInt());
    else if (a.startsWith("gain ")) Wake::setGain(a.substring(5).toFloat());
    else if (a == "debug on" || a == "debug off") Wake::setDebug(a == "debug on");
    else if (!a.isEmpty() && a != "status") Serial.println("usage: wake [status|on|off|cutoff <0-1>|window <n>|gain <x>|debug on|debug off]");
    Wake::printStatus();
  } else if (line == "llm" || line.startsWith("llm ")) {
    String a = line.length() > 3 ? line.substring(4) : String();
    a.trim();
    String url;
    Brain::getLocalServer(url);
    if (a == "local" || a == "cloud") {
      Brain::setLocal(a == "local");
    } else if (a == "test") {
      String msg;
      Brain::probeLocal(msg);
      Serial.printf("llm test: %s\n", msg.c_str());
    } else if (a.startsWith("url ")) {
      a = a.substring(4);
      if (!Brain::setLocalServer(a)) Serial.println("usage: llm url http://<ip>:8000");
    } else if (!a.isEmpty()) {
      Serial.println("usage: llm [local|cloud|test|url <http://ip:8000>]");
    }
    Brain::getLocalServer(url);
    Serial.printf("llm: %s | TARS server %s | cloud model %s\n", Brain::local() ? "LOCAL" : "CLOUD", url.c_str(), LLM_MODEL);
  } else if (line == "web" || line == "web on" || line == "web off") {
    if (line == "web on") Web::start();
    else if (line == "web off") Web::stop();
    else Serial.println(Web::statusLine());
    if (line != "web") Serial.println(line == "web on" ? "web: starting..." : "web: stopping...");
  } else if (line == "save") {
    Settings::save();
  } else if (line == "sd") {
    Store::printStatus();
  } else if (line == "log on" || line == "log off") {
    Store::setConversationLog(line == "log on");
    Serial.printf("log: conversations %s (use `save` to keep this setting)\n", line == "log on" ? "on" : "off");
  } else if (line == "log" || line.startsWith("log tail")) {
    Store::tail(line.length() > 9 ? line.substring(9).toInt() : 2000);
  } else if (line == "memory") {
    Serial.print(Brain::memoryNumbered());
  } else if (line.startsWith("forget ")) {
    String a = line.substring(7);
    a.trim();
    const int r = Brain::memoryForget(a);
    Serial.println(r > 0 ? "forgotten" : r == 0 ? "no such number, see `memory`" : "cannot reach the TARS server on the Mac");
  } else if (line == "history clear") {
    Brain::clearHistory();
    Serial.println("conversation history cleared");
  } else if (line == "persona reload") {
    Settings::reloadPersona();
  } else if (line == "persona reset") {
    Settings::resetPersona();
  } else if (line == "status") {
    Brain::printStatus();
  } else if (line == "mic on" || line == "mic off") {
    Mic::setMeter(line == "mic on");
    Serial.printf("mic meter %s\n", line == "mic on" ? "on" : "off");
  } else if (line.startsWith("vol ")) {
    Audio::setVolume(line.substring(4).toFloat());
    Serial.printf("volume -> %.2f\n", Audio::volume());
  } else {
    Serial.println("commands: emo <name> | emo list | chord <name> | chord list | vol <0-1> | tone | mic on | mic off | listen | playback | ask <text> | look [question] | snap | res [vga|svga|xga|sxga|uxga] | say <text> | ttsmodel <slug> [rate] [voice] | llm [local|cloud|test|url <u>] | fx [...] | wake [...] | web [on|off] | save | sd | log [on|off|tail [bytes]] | rule [list|add|on|off|del|test|clear|sources] | agenda [refresh] | memory | forget <n|all> | history clear | persona reload|reset | status");
  }
}

// Hold the button to record, release to send.
static int buttonIdle = HIGH;  // pin level while the button is not pressed

static void pollButton() {
  static bool held = false, raw = false;
  static uint32_t downMs = 0, rawSince = 0;
  const uint32_t now = millis();
  // The idle level is learned at boot (see setup), so the button works wired either way round.
  const bool r = digitalRead(PIN_BUTTON) != buttonIdle;
  if (r != raw) { raw = r; rawSince = now; }  // restart the stability timer on every edge
  // Accept a new state only after it stays put: quick to press, slower to release so contact
  // chatter during a hold doesn't cut the recording.
  const uint32_t need = raw ? 25 : 120;
  if (raw == held || now - rawSince < need) return;
  held = raw;
  if (held) {
    if (Brain::busy() || Mic::recording()) { Serial.println("button: busy, press ignored"); return; }
    if (Mic::startHold()) {
      downMs = now;
      Eyes::set(Emotion::Listening);
      Brain::prewarm();  // the TLS handshake happens while you speak
      Serial.println("button: recording... release to send");
    }
  } else if (Mic::holding()) {
    if (now - downMs < BUTTON_MIN_HOLD_MS) Serial.println("button: too short, ignored");
    Mic::releaseHold();
  }
}

void setup() {
  Serial.begin(115200);
  // Native USB CDC re-enumerates after reset/upload; wait for the monitor so the boot log isn't lost.
  for (uint32_t t = millis(); !Serial && millis() - t < 4000;) delay(10);
  delay(300);
  Serial.println("\nTARS boot");
  Serial.printf("PSRAM: %u KB (free %u KB)\n", ESP.getPsramSize() / 1024,
                ESP.getFreePsram() / 1024);
  Store::begin();  // SD first: it holds the settings, persona and memory the other modules start with
  Settings::load();
  Settings::reloadPersona();
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  delay(50);
  buttonIdle = digitalRead(PIN_BUTTON);  // assume the button is not pressed at power-on
  Eyes::begin();
  Wake::begin();  // before the mic task starts feeding it
  Mic::begin();  // before Audio: the PDM receiver only works on I2S0, so it must claim it first
  Audio::begin();
  Audio::play(Chord::Hello);  // boot chime: lets you test the speaker without typing commands
  Brain::begin();
  Telegram::begin();
  Agenda::begin();  // calendar reminders: refreshes from the TARS server in the background
  Rules::begin();  // after the SD card and Telegram: rules load from the card and alerts go out through the bot
  Web::begin(digitalRead(PIN_BUTTON) != buttonIdle);  // holding the button at power-on skips the web server
  printEmotions();
  Store::event("boot: reset reason %s, internal heap %u KB free (largest block %u KB), PSRAM %u KB free", Store::resetReason(),
               (unsigned)(ESP.getFreeHeap() / 1024), (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
               (unsigned)(ESP.getFreePsram() / 1024));
  Serial.printf("button on D0: idle level %s, press = %s (hold to record)\n", buttonIdle ? "HIGH" : "LOW", buttonIdle ? "LOW" : "HIGH");
}

void loop() {
  static uint32_t lastBeat = 0;
  
  Brain::tick();
  Camera::tick();
  Store::tick();
  Web::tick();
  pollButton();

  // Sleepy eyes after a minute of nothing; any button press, command or reply wakes TARS.
  if (Mic::recording() || Brain::busy()) {
    lastActivity = millis();
    asleep = false;
  } else if (!asleep && Brain::online() && millis() - lastActivity > SLEEP_AFTER_MS) {
    asleep = true;
    Eyes::set(Emotion::Sleepy);
  }

  // "Hey TARS": same as a button press, except the recording ends on silence. The ack chime plays first and
  // the mic only opens once it has finished, so TARS doesn't record his own blip.
  static bool listenPending = false;
  static uint32_t listenSince = 0;
  if (Wake::pollDetected()) {
    if (Brain::busy() || Mic::recording() || listenPending) {
      Serial.println("wake: heard the wake word but busy, ignored");
      Store::event("wake: detected but busy, ignored");
    } else {
      Serial.println("wake: heard the wake word");
      Store::event("wake: detected");
      wake();
      Eyes::set(Emotion::Listening);
      Brain::prewarm();
      Audio::play(Chord::Wake);
      listenPending = true;
      listenSince = millis();
    }
  }
  if (listenPending && ((!Audio::busy() && !Mic::muted()) || millis() - listenSince > 2000)) {
    listenPending = false;
    if (!Mic::startRecording(WAKE_RECORD_MS)) Eyes::set(Emotion::Neutral);
  }

  size_t samples;
  if (Mic::pollFinished(samples)) {
    if (samples >= Mic::SAMPLE_RATE * BUTTON_MIN_HOLD_MS / 1000) {
      Serial.printf("recorded %.1f s (type playback to hear it); asking TARS...\n", samples / (float)Mic::SAMPLE_RATE);
      Brain::askAudio(Mic::lastRecording(samples), samples);
    } else {
      Serial.println(samples ? "too short, ignored" : "nothing heard");
      Eyes::set(Emotion::Confused);
    }
  }

  if (Serial.available()) {
    handleCommand(Serial.readStringUntil('\n'));
  }
  delay(10);
}
