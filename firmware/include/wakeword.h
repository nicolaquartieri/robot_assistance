#pragma once
#include <Arduino.h>

// Always-on "Hey TARS": a microWakeWord streaming model (TFLite Micro) fed from the mic task.
// Audio features and the model run on their own task on core 1.
namespace Wake {
bool begin();                                  // load the embedded model and start the task; false = wake word unavailable
void feed(const int16_t* raw, size_t n);       // raw PDM samples from the mic task (gain is applied here)
void hold();                                   // the mic isn't listening (TARS speaks, a recording runs): drop state until feed() resumes
bool pollDetected();                           // true once per detection
void setEnabled(bool on);
bool enabled();
void setCutoff(float p);                       // 0..1
void setWindow(int n);
void setGain(float g);
float getCutoff();
int getWindow();
float getGain();
void setDebug(bool on);                        // print the live probability
int bestAvg();                                 // best average probability since the last status, 0..255
uint32_t detectionCount();
void printStatus();
}
