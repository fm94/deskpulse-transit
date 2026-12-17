// Runtime data shared between the network task and the UI.
#pragma once
#include <Arduino.h>
#include "config.h"

enum DepKind : uint8_t { DEP_METRO = 0, DEP_TRAM = 1, DEP_BUS = 2, DEP_RAIL = 3 };

struct Departure {
  char    line[10];      // "U3", "43", "48A", "S80", "REX 6"
  char    towards[44];   // destination
  char    platform[6];   // Steig / platform (may be empty)
  int16_t countdown;     // minutes until departure (0 = now)
  uint8_t kind;          // DepKind
};

struct TransitData {
  bool     valid;           // at least one successful refresh
  bool     error;           // last Wiener Linien fetch failed
  int      lastHttpWl;      // last WL HTTP code (or negative transport error)
  int      lastHttpRail;    // last OEBB HTTP code
  uint32_t lastOkMs;        // millis() of last successful fetch
  uint32_t updatedEpoch;    // epoch of last successful fetch
  uint8_t  rowCount;
  Departure rows[MAX_DEP];
  char     stopName[44];    // nearest stop (header)
  char     message[80];     // last error / hint shown on the board
  char     stopsSummary[220]; // comma separated nearby stop names
  uint8_t  rblCount;        // number of nearby Wiener Linien RBLs
  uint8_t  railCount;       // number of nearby OEBB stations
  char     railStation[48]; // nearest OEBB rail station (if any)
  bool     demo;
  uint8_t  wlRows;          // raw candidate counts (debug)
  uint8_t  railRows;
  char     railDebug[150];

  void clear() {
    valid = false; error = false; lastHttpWl = 0; lastHttpRail = 0;
    lastOkMs = 0; updatedEpoch = 0; rowCount = 0; demo = false;
    stopName[0] = 0; message[0] = 0; stopsSummary[0] = 0;
    rblCount = 0; railCount = 0; railStation[0] = 0;
    wlRows = 0; railRows = 0; railDebug[0] = 0;
    memset(rows, 0, sizeof(rows));
  }
};
