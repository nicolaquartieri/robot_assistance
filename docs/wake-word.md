# Wake word ("Hey TARS")

TARS listens for a wake word on-device with a [microWakeWord](https://github.com/kahrendt/microWakeWord) streaming model
(TFLite Micro). Nothing leaves the device until the wake word fires; then the normal listen -> LLM -> speak flow runs.
The push-to-talk button keeps working at all times.

## How it fits together
- `src/mic_in.cpp` hands raw PDM frames to `Wake::feed()` while nothing else uses the mic (not while TARS speaks or a recording runs).
- `src/wakeword.cpp` runs on core 1: audio frontend (40 mel features per 30 ms, 10 ms step) -> model every ~30 ms ->
  sliding-window average of the probability -> detection. Frontend library: `lib/micro_speech_features` (Apache-2.0,
  from ESPHome's `esp-micro-speech-features`). TFLite Micro and esp-nn come precompiled with the Arduino core.
- The model is embedded from `models/wake.tflite`. Cutoff, window and arena size are in `include/config.h`.
- On detection `main.cpp` plays a short blip, shows the listening eyes, and opens the mic once the blip has finished.

## Currently installed
`models/wake.tflite` is the custom **"Hey TARS"** model (trained with microWakeWord). Say "Hey TARS" to test. Tune the cutoff live with `wake cutoff <0-1>` or on the Voice & wake tab of the web panel ([web.md](web.md)).
To use another microWakeWord model, replace `models/wake.tflite` (and see `tools/use_wake_model.py`).

## Console commands
```
wake                  status: cutoff, window, gain, detections, inference time, best probability seen
wake on | wake off    enable or pause detection
wake debug on         print the live probability while you talk (off again with `wake debug off`)
wake cutoff 0.9       lower = more sensitive (more false triggers), higher = stricter
wake window 5         number of model windows averaged
wake gain 8           software gain for the wake path (raise if `best probability` stays low, lower if speech clips)
```
Tuning loop: `wake debug on`, say the phrase from where you normally sit, and watch the averages. A good model's average
rises well above the cutoff on the phrase and stays low on everything else.

## Training "Hey TARS"
1. Open microWakeWord's `basic_training_notebook.ipynb` (linked from its README) in Colab with a GPU runtime.
2. Set the target phrase to `hey tars`. Synthetic voices read text, so spell it the way a TTS says it; adding variants such as
   `hey tarz` and `hey tars,` widens the pronunciations. Keep real hard negatives in mind: `hey cars`, `hey stars`, `hey mars`,
   `hey there`, `tars` on its own.
3. Train. The author warns a first model may be unusable and recommends iterating on sample generation and the class weights
   (raising the negative class weight lowers false accepts).
4. Download the `.tflite` and its `.json` manifest into one folder, then:
   ```
   python3 tools/use_wake_model.py path/to/hey_tars.json
   ~/.platformio/penv/bin/pio run -e tars -t upload
   ```
   The script copies the model to `firmware/models/wake.tflite` and updates `WAKE_CUTOFF`, `WAKE_WINDOW`, `WAKE_ARENA_BYTES`.
5. Tune with `wake debug on` and the cutoff command, then put the final cutoff into `config.h`.

## Behaviour notes
- Detection pauses while TARS speaks and for ~0.6 s afterwards, and for ~1.5 s after each trigger.
- A wake word heard while TARS is thinking is ignored (logged).
- If the model can't load, the log says why and TARS runs button-only.
- The wake path uses its own gain (`WAKE_GAIN`), because the recording path's 18x gain clips normal speech.
