// XPT2046 resistive touch wrapper (own SPI bus on the CYD).
#pragma once
#include <Arduino.h>

void touchBegin();
// Poll the panel: returns true while a touch is down, with mapped pixel coords
// and pressure. Returns false otherwise.
bool touchPoll(int16_t &x, int16_t &y, int16_t &z);
// Debug: stream raw touch samples to Serial.
void touchSetLog(bool on);
