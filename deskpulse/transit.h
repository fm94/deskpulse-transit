// Live Vienna public transport data: Wiener Linien OGD realtime (U-Bahn, tram,
// bus) plus OEBB HAFAS station board (S-Bahn / regional / long-distance rail).
#pragma once
#include <Arduino.h>
#include "settings.h"

// Call once from setup() before netBegin().
void transitBegin();

// Force a refresh; mask bits: 1 = stop discovery, 2 = Wiener Linien, 4 = OEBB rail.
void transitForce(uint8_t mask);

// Called from the network task loop while online (timeSynced = clock valid).
void transitService(const Settings &s, bool timeSynced);

// Web UI helper: search the Wiener Linien stop directory by name.
// Returns JSON {"results":[{"name":..,"lat":..,"lon":..},..]} in jsonOut.
// Blocking; returns false if the directory could not be read.
bool transitSearchStops(const char *query, String &jsonOut);

// Serial debug dump of discovered stops and raw departure lists.
void transitDebugDump(Print &out);
