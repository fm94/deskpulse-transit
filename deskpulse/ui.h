// DeskPulse Transit display manager: Vienna departure board (red shield frame,
// black screen, yellow DIN text) + setup / connecting / online cards.
#pragma once
#include <Arduino.h>
#include <TFT_eSPI.h>

extern TFT_eSPI tft;

void uiBegin();
void uiService();
void uiSetBacklight(uint8_t percent);
void uiInvalidate();

// Debug: sample departures so the board can be inspected without network.
void uiSetDemo(bool on);
// Debug: fill the screen with known colours and print their readback values.
void uiRunColorCal();
// Debug: show 8 pure colour patches on the panel (tap to leave).
void uiShowColorBars();
// Debug: stream the current panel content as a 24-bit BMP (320x240, bottom-up).
void uiCaptureBmp(Print &out);
