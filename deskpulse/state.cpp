#include "state.h"
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <string.h>

static SemaphoreHandle_t g_mux = nullptr;
static Settings     g_cfg;
static uint32_t     g_cfgSeq = 0;
static TransitData  g_data;
static uint32_t     g_dataSeq = 0;
static NetStatus    g_net;

void stateInit() {
  if (g_mux) return;
  g_mux = xSemaphoreCreateMutex();
  settingsLoad(g_cfg);
  g_data.clear();
  memset(&g_net, 0, sizeof(g_net));
  g_net.state = NET_BOOT;
  strlcpy(g_net.message, "", sizeof(g_net.message));
  g_cfgSeq = 1;
  g_dataSeq = 0;
}

static void lock()   { if (g_mux) xSemaphoreTake(g_mux, portMAX_DELAY); }
static void unlock() { if (g_mux) xSemaphoreGive(g_mux); }

void stateSettingsGet(Settings &out) {
  lock();
  out = g_cfg;
  unlock();
}

uint32_t stateSettingsSeq() {
  lock();
  uint32_t v = g_cfgSeq;
  unlock();
  return v;
}

void stateSettingsSet(const Settings &s) {
  settingsSave(s);
  lock();
  g_cfg = s;
  g_cfgSeq++;
  unlock();
}

void stateTransitGet(TransitData &out) {
  lock();
  out = g_data;
  unlock();
}

uint32_t stateTransitSeq() {
  lock();
  uint32_t v = g_dataSeq;
  unlock();
  return v;
}

void stateTransitSet(const TransitData &d) {
  lock();
  g_data = d;
  g_dataSeq++;
  unlock();
}

void stateNetGet(NetStatus &out) {
  lock();
  out = g_net;
  unlock();
}

void stateNetSet(const NetStatus &s) {
  lock();
  uint8_t prev = g_net.state;
  g_net = s;
  if (prev != s.state) g_net.stateSinceMs = millis();
  unlock();
}
