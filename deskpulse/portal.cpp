#include "portal.h"
// FS.h must be seen before TFT_eSPI: TFT_eSPI defines FS_NO_GLOBALS when
// SMOOTH_FONT is set, which would hide the global FS alias WebServer needs.
#include <FS.h>
#include "config.h"
#include "state.h"
#include "transit.h"
#include "ui.h"
#include "webui.h"
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Update.h>
#include <ArduinoJson.h>

static WebServer server(80);
static DNSServer dns;
static bool dnsActive = false;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static const char *stateName(uint8_t st) {
  switch (st) {
    case NET_AP: return "ap";
    case NET_CONNECTING: return "connecting";
    case NET_ONLINE: return "online";
    default: return "boot";
  }
}

static void sendJson(int code, JsonDocument &doc) {
  String out;
  serializeJson(doc, out);
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", out);
}

static void addPublicSettings(JsonObject o, const Settings &s) {
  o["wifiSsid"] = s.wifiSsid;
  o["wifiConfigured"] = s.wifiSsid[0] != 0;
  o["host"] = s.host;
  o["lat"] = s.lat;
  o["lon"] = s.lon;
  o["radiusM"] = s.radiusM;
  o["brightness"] = s.brightness;
  o["invert"] = s.invert;
  o["bgr"] = s.bgr;
}

static void addTransit(JsonObject t, const TransitData &d) {
  t["valid"] = d.valid;
  t["error"] = d.error;
  t["lastHttpWl"] = d.lastHttpWl;
  t["lastHttpRail"] = d.lastHttpRail;
  t["ageSec"] = d.lastOkMs ? (uint32_t)((millis() - d.lastOkMs) / 1000UL) : 0xFFFFFFFFu;
  t["updatedEpoch"] = d.updatedEpoch;
  t["stopName"] = d.stopName;
  t["message"] = d.message;
  t["rblCount"] = d.rblCount;
  t["railCount"] = d.railCount;
  t["railStation"] = d.railStation;
  t["stopsSummary"] = d.stopsSummary;
  t["demo"] = d.demo;
  t["wlRows"] = d.wlRows;
  t["railRows"] = d.railRows;
  t["railDebug"] = d.railDebug;
  JsonArray rows = t["rows"].to<JsonArray>();
  for (int i = 0; i < d.rowCount; i++) {
    const Departure &r = d.rows[i];
    JsonObject o = rows.add<JsonObject>();
    o["line"] = r.line;
    o["towards"] = r.towards;
    o["platform"] = r.platform;
    o["countdown"] = r.countdown;
    o["kind"] = r.kind;
  }
}

// ---------------------------------------------------------------------------
// Handlers
// ---------------------------------------------------------------------------
static void handleRoot() {
  server.sendHeader("Cache-Control", "no-cache");
  server.send_P(200, "text/html", WEBUI_HTML);
}

static void handleStatus() {
  NetStatus net;
  stateNetGet(net);
  Settings s;
  stateSettingsGet(s);
  TransitData snap;
  stateTransitGet(snap);

  JsonDocument doc;
  JsonObject root = doc.to<JsonObject>();
  root["fw"] = DP_VERSION;
  root["build"] = DP_BUILD;
  root["chip"] = ESP.getChipModel();
  uint64_t mac = ESP.getEfuseMac();
  char macStr[18];
  snprintf(macStr, sizeof(macStr), "%02X:%02X:%02X:%02X:%02X:%02X",
           (unsigned)(mac >> 40) & 0xFF, (unsigned)(mac >> 32) & 0xFF, (unsigned)(mac >> 24) & 0xFF,
           (unsigned)(mac >> 16) & 0xFF, (unsigned)(mac >> 8) & 0xFF, (unsigned)mac & 0xFF);
  root["mac"] = macStr;
  root["uptime"] = millis() / 1000UL;
  root["heap"] = ESP.getFreeHeap();
  root["state"] = stateName(net.state);
  root["ip"] = net.ip;
  root["rssi"] = net.rssi;
  root["apSsid"] = net.apSsid;
  root["msg"] = net.message;
  root["timeSynced"] = net.timeSynced;
  root["epoch"] = (uint32_t)time(nullptr);
  root["wifiStatus"] = net.wifiStatus;
  addPublicSettings(root["settings"].to<JsonObject>(), s);
  addTransit(root["transit"].to<JsonObject>(), snap);
  sendJson(200, doc);
}

static void handleSettings() {
  if (!server.hasArg("plain")) { server.send(400, "application/json", "{\"error\":\"no body\"}"); return; }
  JsonDocument doc;
  if (deserializeJson(doc, server.arg("plain")) || !doc.is<JsonObject>()) {
    server.send(400, "application/json", "{\"error\":\"bad json\"}");
    return;
  }
  Settings cur;
  stateSettingsGet(cur);
  Settings next = cur;
  settingsApplyPatch(next, doc.as<JsonObjectConst>());
  bool wifiChanged = strcmp(cur.wifiSsid, next.wifiSsid) != 0 || strcmp(cur.wifiPass, next.wifiPass) != 0;
  bool locChanged = fabsf(cur.lat - next.lat) > 1e-5f || fabsf(cur.lon - next.lon) > 1e-5f ||
                    cur.radiusM != next.radiusM;
  stateSettingsSet(next);
  if (locChanged) transitForce(0xFF);
  else if (next.wifiSsid[0]) transitForce(0x06);
  uiInvalidate();

  JsonDocument out;
  JsonObject root = out.to<JsonObject>();
  root["ok"] = true;
  root["wifiChanged"] = wifiChanged;
  addPublicSettings(root["settings"].to<JsonObject>(), next);
  sendJson(200, out);
}

static void handleScan() {
  int n = WiFi.scanNetworks(false, true);
  struct Entry { char ssid[33]; int rssi; int enc; };
  static Entry entries[24];
  int count = 0;
  if (n > 0) {
    for (int i = 0; i < n && count < 24; i++) {
      String ssid = WiFi.SSID(i);
      if (ssid.length() == 0 || ssid.length() > 32) continue;
      bool merged = false;
      for (int j = 0; j < count; j++) {
        if (strcmp(entries[j].ssid, ssid.c_str()) == 0) {
          if (WiFi.RSSI(i) > entries[j].rssi) entries[j].rssi = WiFi.RSSI(i);
          merged = true;
          break;
        }
      }
      if (merged) continue;
      strlcpy(entries[count].ssid, ssid.c_str(), sizeof(entries[count].ssid));
      entries[count].rssi = WiFi.RSSI(i);
      entries[count].enc = (int)WiFi.encryptionType(i);
      count++;
    }
  }
  WiFi.scanDelete();
  for (int i = 1; i < count; i++) {
    Entry key = entries[i];
    int j = i - 1;
    while (j >= 0 && entries[j].rssi < key.rssi) { entries[j + 1] = entries[j]; j--; }
    entries[j + 1] = key;
  }
  JsonDocument doc;
  JsonArray arr = doc.to<JsonArray>();
  for (int i = 0; i < count; i++) {
    JsonObject o = arr.add<JsonObject>();
    o["ssid"] = entries[i].ssid;
    o["rssi"] = entries[i].rssi;
    o["enc"] = entries[i].enc;
  }
  sendJson(200, doc);
}

static void handleStopSearch() {
  if (!server.hasArg("q")) { server.send(400, "application/json", "{\"error\":\"missing q\"}"); return; }
  String out;
  bool ok = transitSearchStops(server.arg("q").c_str(), out);
  if (!ok) {
    server.send(503, "application/json", "{\"error\":\"stop directory unavailable, try again\"}");
    return;
  }
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", out);
}

static void handleRefresh() {
  transitForce(0xFF);
  server.send(200, "application/json", "{\"ok\":true}");
}

static void handleReboot() {
  server.send(200, "application/json", "{\"ok\":true,\"reboot\":true}");
  delay(250);
  ESP.restart();
}

static void handleFactory() {
  Settings def;
  settingsDefaults(def);
  stateSettingsSet(def);
  server.send(200, "application/json", "{\"ok\":true,\"reboot\":true}");
  delay(250);
  ESP.restart();
}

// ---------------------------------------------------------------------------
// OTA firmware upload (multipart form field "firmware")
// ---------------------------------------------------------------------------
static bool otaOk = false;
static bool otaBegun = false;

static void handleOtaUpload() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    otaOk = false;
    otaBegun = false;
    Serial.printf("[ota] start %s (%u bytes)\n", up.filename.c_str(), (unsigned)up.totalSize);
    if (Update.begin(UPDATE_SIZE_UNKNOWN)) otaBegun = true;
    else Serial.printf("[ota] begin failed: %s\n", Update.errorString());
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (otaBegun) {
      if (Update.write(up.buf, up.currentSize) != up.currentSize) {
        Serial.printf("[ota] write failed: %s\n", Update.errorString());
        Update.abort();
        otaBegun = false;
      }
    }
  } else if (up.status == UPLOAD_FILE_END) {
    if (otaBegun) {
      otaOk = Update.end(true);
      Serial.printf("[ota] end ok=%d size=%u %s\n", otaOk, (unsigned)up.totalSize, otaOk ? "" : Update.errorString());
    }
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    otaBegun = false;
    Serial.println("[ota] aborted");
  }
}

static void handleOtaDone() {
  if (otaOk) {
    server.send(200, "application/json", "{\"ok\":true,\"reboot\":true}");
    delay(400);
    ESP.restart();
  } else {
    String msg = String("{\"ok\":false,\"error\":\"") + Update.errorString() + "\"}";
    server.send(500, "application/json", msg);
  }
}

static void handleTestPattern() {
  uiShowColorBars();
  server.send(200, "application/json", "{\"ok\":true}");
}

static void handleScreenshot() {
  uint32_t imgSize = 54UL + (uint32_t)LCD_W * LCD_H * 3UL;
  server.setContentLength(imgSize);
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Connection", "close");
  server.send(200, "image/bmp", "");
  uiCaptureBmp(server.client());
  server.client().stop();
}

static void handleNotFound() {
  NetStatus net;
  stateNetGet(net);
  if (net.state == NET_AP) {
    server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
    server.send(302, "text/plain", "");
    return;
  }
  if (server.uri().startsWith("/api/")) {
    server.send(404, "application/json", "{\"error\":\"not found\"}");
  } else {
    server.sendHeader("Location", "/", true);
    server.send(302, "text/plain", "");
  }
}

// ---------------------------------------------------------------------------
// Public
// ---------------------------------------------------------------------------
void portalBegin() {
  server.on("/", HTTP_GET, handleRoot);
  server.on("/favicon.ico", HTTP_GET, []() { server.send(204, "text/plain", ""); });
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/settings", HTTP_POST, handleSettings);
  server.on("/api/scan", HTTP_GET, handleScan);
  server.on("/api/stops", HTTP_GET, handleStopSearch);
  server.on("/api/refresh", HTTP_POST, handleRefresh);
  server.on("/api/reboot", HTTP_POST, handleReboot);
  server.on("/api/factory", HTTP_POST, handleFactory);
  server.on("/api/ota", HTTP_POST, handleOtaDone, handleOtaUpload);
  server.on("/api/screenshot.bmp", HTTP_GET, handleScreenshot);
  server.on("/api/testpattern", HTTP_POST, handleTestPattern);
  server.onNotFound(handleNotFound);

  // bring up the Wi-Fi driver + lwIP before opening the listening socket
  if (WiFi.getMode() == WIFI_OFF) WiFi.mode(WIFI_STA);
  server.begin();
  Serial.println("[portal] web server started");
}

void portalLoop() {
  NetStatus net;
  stateNetGet(net);
  if (net.state == NET_AP) {
    if (!dnsActive) {
      dns.start(53, "*", WiFi.softAPIP());
      dnsActive = true;
    }
    if (dnsActive) dns.processNextRequest();
  } else if (dnsActive) {
    dns.stop();
    dnsActive = false;
  }
  server.handleClient();
}
