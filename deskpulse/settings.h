// Device configuration: defaults, NVS persistence and JSON patching.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>

struct Settings {
  char     wifiSsid[33];
  char     wifiPass[65];
  char     host[32];
  float    lat;
  float    lon;
  uint16_t radiusM;     // nearby search radius in metres
  uint8_t  brightness;  // 0..100
  bool     invert;      // panel colour inversion (this CYD variant needs it ON)
  bool     bgr;         // panel colour order: true = BGR, false = RGB
};

void settingsDefaults(Settings &s);
bool settingsLoad(Settings &s);
bool settingsSave(const Settings &s);

// Full serialization (including secrets) for NVS.
void settingsToJson(const Settings &s, JsonObject root);

// Apply an API patch to `s` (blank wifi password keeps the current one).
void settingsApplyPatch(Settings &s, JsonObjectConst root);
