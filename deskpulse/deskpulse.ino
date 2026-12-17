// DeskPulse Transit — Vienna public transport departure board for the
// ESP32-2432S028R (Cheap Yellow Display).
#include <Arduino.h>
#include "config.h"
#include "state.h"
#include "net.h"
#include "ui.h"
#include "portal.h"
#include "touch.h"
#include "transit.h"

static String g_cmd;

static void handleSerialCommand(const String &cmd) {
  if (cmd == "shot") {
    Serial.println("SHOT_BEGIN");
    Serial.flush();
    uiCaptureBmp(Serial);
    Serial.println();
    Serial.println("SHOT_END");
    Serial.flush();
  } else if (cmd == "info") {
    NetStatus n;
    stateNetGet(n);
    Settings s;
    stateSettingsGet(s);
    TransitData d;
    stateTransitGet(d);
    Serial.printf("state=%d timeSynced=%d ip=%s rssi=%d heap=%u ssid=%s\n",
                  n.state, n.timeSynced ? 1 : 0, n.ip, n.rssi, (unsigned)ESP.getFreeHeap(), s.wifiSsid);
    Serial.printf("loc=%.4f,%.4f radius=%um stops=%u stop=%s rail=%s rows=%u msg=%s\n",
                  s.lat, s.lon, (unsigned)s.radiusM, (unsigned)d.rblCount, d.stopName, d.railStation,
                  (unsigned)d.rowCount, d.message);
  } else if (cmd == "transit") {
    transitDebugDump(Serial);
  } else if (cmd == "restart") {
    Serial.println("restarting...");
    delay(100);
    ESP.restart();
  } else if (cmd == "demo") {
    static bool on = false;
    on = !on;
    uiSetDemo(on);
    Serial.printf("demo %s\n", on ? "on" : "off");
  } else if (cmd == "cal") {
    uiRunColorCal();
  } else if (cmd == "palette") {
    uiShowColorBars();
    Serial.println("colour bars shown - tap the screen to return");
  } else if (cmd == "tlog") {
    static bool on = false;
    on = !on;
    touchSetLog(on);
    Serial.printf("touch log %s\n", on ? "on" : "off");
  } else if (cmd == "invert") {
    Settings s;
    stateSettingsGet(s);
    s.invert = !s.invert;
    stateSettingsSet(s);
    Serial.printf("invert=%d\n", s.invert ? 1 : 0);
  } else if (cmd == "refresh") {
    transitForce(0xFF);
    Serial.println("refresh requested");
  }
}

void setup() {
  Serial.begin(115200);
  delay(150);
  Serial.println();
  Serial.printf("[boot] %s v%s build %s\n", DP_NAME, DP_VERSION, DP_BUILD);

  stateInit();
  uiBegin();
  portalBegin();
  transitBegin();
  netBegin();
  Serial.println("[boot] ready");
}

void loop() {
  uiService();
  portalLoop();

  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      g_cmd.trim();
      if (g_cmd.length()) handleSerialCommand(g_cmd);
      g_cmd = "";
    } else if (g_cmd.length() < 48) {
      g_cmd += c;
    }
  }
  delay(2);
}
