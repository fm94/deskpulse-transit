#include "net.h"
#include "config.h"
#include "state.h"
#include "transit.h"
#include <WiFi.h>
#include <ESPmDNS.h>
#include <time.h>
#include <string.h>

static TaskHandle_t g_netTask = nullptr;

static void publish(uint8_t state, const char *msg) {
  NetStatus ns;
  stateNetGet(ns);
  ns.state = state;
  if (msg) strlcpy(ns.message, msg, sizeof(ns.message));
  else ns.message[0] = 0;
  ns.wifiStatus = (int)WiFi.status();
  bool sta = WiFi.status() == WL_CONNECTED;
  ns.rssi = sta ? WiFi.RSSI() : 0;
  ns.timeSynced = time(nullptr) > 1700000000;
  if (state == NET_ONLINE) strlcpy(ns.ip, WiFi.localIP().toString().c_str(), sizeof(ns.ip));
  else if (state == NET_AP) {
    strlcpy(ns.ip, WiFi.softAPIP().toString().c_str(), sizeof(ns.ip));
    strlcpy(ns.apSsid, WiFi.softAPSSID().c_str(), sizeof(ns.apSsid));
  } else ns.ip[0] = 0;
  stateNetSet(ns);
}

static void netTask(void *arg) {
  (void)arg;
  char appliedSsid[33] = "";
  char appliedPass[65] = "";
  char appliedHost[32] = "";
  bool online = false;
  bool apActive = false;
  uint32_t apOffAt = 0;
  bool ntpConfigured = false;
  uint32_t lastNtpTry = 0;
  uint32_t lastPub = 0;

  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);

  for (;;) {
    Settings s;
    stateSettingsGet(s);
    NetStatus ns;
    stateNetGet(ns);

    auto enterAp = [&](const char *msg) {
      if (!apActive || WiFi.getMode() != WIFI_AP) {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_AP);
        WiFi.softAP(AP_SSID_PREFIX);
        apActive = true;
        apOffAt = 0;
      }
      strlcpy(appliedSsid, s.wifiSsid, sizeof(appliedSsid));
      strlcpy(appliedPass, s.wifiPass, sizeof(appliedPass));
      publish(NET_AP, msg ? msg : "");
    };

    // ---- no credentials: setup hotspot ----
    if (s.wifiSsid[0] == 0) {
      bool changed = strcmp(appliedSsid, s.wifiSsid) != 0 || strcmp(appliedPass, s.wifiPass) != 0;
      if (!apActive || ns.state != NET_AP || changed) enterAp("");
      vTaskDelay(pdMS_TO_TICKS(200));
      continue;
    }

    bool credsChanged = strcmp(appliedSsid, s.wifiSsid) != 0 || strcmp(appliedPass, s.wifiPass) != 0;

    // ---- (re)connect attempt ----
    if (!online || credsChanged) {
      if (online) { WiFi.disconnect(); online = false; }
      publish(NET_CONNECTING, "");
      if (apActive) {
        if (WiFi.getMode() != WIFI_AP_STA) WiFi.mode(WIFI_AP_STA);
      } else {
        WiFi.mode(WIFI_STA);
        WiFi.setHostname(s.host);
      }
      WiFi.setSleep(false);
      WiFi.begin(s.wifiSsid, s.wifiPass);
      strlcpy(appliedSsid, s.wifiSsid, sizeof(appliedSsid));
      strlcpy(appliedPass, s.wifiPass, sizeof(appliedPass));

      bool ok = false, aborted = false;
      uint32_t t0 = millis();
      while (millis() - t0 < 16000) {
        if (WiFi.status() == WL_CONNECTED) { ok = true; break; }
        Settings s2;
        stateSettingsGet(s2);
        if (strcmp(s2.wifiSsid, appliedSsid) != 0 || strcmp(s2.wifiPass, appliedPass) != 0) { aborted = true; break; }
        vTaskDelay(pdMS_TO_TICKS(100));
      }
      if (aborted) {
        WiFi.disconnect();
        vTaskDelay(pdMS_TO_TICKS(50));
        continue;
      }
      if (!ok) {
        int st = (int)WiFi.status();
        WiFi.disconnect(true);
        char msg[96];
        if (st == WL_NO_SSID_AVAIL) snprintf(msg, sizeof(msg), "Network \"%s\" not found", s.wifiSsid);
        else if (st == WL_CONNECT_FAILED) snprintf(msg, sizeof(msg), "Couldn't join \"%s\" - check the password", s.wifiSsid);
        else snprintf(msg, sizeof(msg), "Couldn't join \"%s\" (code %d)", s.wifiSsid, st);
        enterAp(msg);
        vTaskDelay(pdMS_TO_TICKS(200));
        continue;
      }

      // connected
      online = true;
      strlcpy(appliedHost, s.host, sizeof(appliedHost));
      MDNS.end();
      if (MDNS.begin(s.host)) MDNS.addService("http", "tcp", 80);
      ntpConfigured = false;
      if (apActive) apOffAt = millis() + 8000;
      publish(NET_ONLINE, "");
      lastPub = millis();
    }

    // ---- online maintenance ----
    if (online) {
      if (WiFi.status() != WL_CONNECTED) {
        publish(NET_CONNECTING, "Reconnecting...");
        WiFi.reconnect();
        uint32_t t0 = millis();
        bool back = false;
        while (millis() - t0 < 20000) {
          if (WiFi.status() == WL_CONNECTED) { back = true; break; }
          vTaskDelay(pdMS_TO_TICKS(200));
        }
        if (!back) {
          online = false;
          WiFi.disconnect(true);
          enterAp("Wi-Fi connection lost");
          vTaskDelay(pdMS_TO_TICKS(200));
          continue;
        }
        publish(NET_ONLINE, "");
        lastPub = millis();
      }

      if (apActive && apOffAt && (int32_t)(millis() - apOffAt) >= 0) {
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_STA);
        apActive = false;
      }

      if (strcmp(appliedHost, s.host) != 0) {
        strlcpy(appliedHost, s.host, sizeof(appliedHost));
        MDNS.end();
        WiFi.setHostname(s.host);
        if (MDNS.begin(s.host)) MDNS.addService("http", "tcp", 80);
      }

      if (!ntpConfigured) {
        configTzTime(DEF_TZ, NTP_SERVER1, NTP_SERVER2, NTP_SERVER3);
        ntpConfigured = true;
        lastNtpTry = millis();
      }
      bool synced = time(nullptr) > 1700000000;
      if (!synced && millis() - lastNtpTry > 60000) {
        configTzTime(DEF_TZ, NTP_SERVER1, NTP_SERVER2, NTP_SERVER3);
        lastNtpTry = millis();
      }

      if (synced != ns.timeSynced || millis() - lastPub > 5000) {
        publish(NET_ONLINE, "");
        lastPub = millis();
      }

      // give SNTP a few seconds after connecting before the first HTTPS call so
      // the certificate dates can be verified
      if (synced) {
        transitService(s, true);
      } else {
        transitService(s, false);
      }

      vTaskDelay(pdMS_TO_TICKS(50));
    } else {
      vTaskDelay(pdMS_TO_TICKS(100));
    }
  }
}

void netBegin() {
  if (g_netTask) return;
  xTaskCreatePinnedToCore(netTask, "dp_net", 28672, nullptr, 1, &g_netTask, 0);
}
