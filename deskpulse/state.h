// Shared state (settings, transit data, net status) guarded by one mutex.
#pragma once
#include <Arduino.h>
#include "settings.h"
#include "data.h"

enum NetState : uint8_t {
  NET_BOOT = 0,
  NET_AP,          // setup hotspot active
  NET_CONNECTING,  // joining Wi-Fi
  NET_ONLINE       // Wi-Fi connected, clock + data running
};

struct NetStatus {
  uint8_t  state;
  bool     timeSynced;
  char     ip[16];
  int      rssi;
  int      wifiStatus;
  char     apSsid[33];
  char     message[96];      // last connect error / AP hint
  uint32_t stateSinceMs;
};

void stateInit();

void stateSettingsGet(Settings &out);
uint32_t stateSettingsSeq();
void stateSettingsSet(const Settings &s);     // saves to NVS + bumps seq

void stateTransitGet(TransitData &out);
uint32_t stateTransitSeq();
void stateTransitSet(const TransitData &d);

void stateNetGet(NetStatus &out);
void stateNetSet(const NetStatus &s);
