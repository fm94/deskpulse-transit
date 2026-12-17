#include "settings.h"
#include "config.h"
#include <Preferences.h>
#include <string.h>

static const char *NVS_NS = "deskpulse";
static const char *NVS_KEY = "cfg";

void settingsDefaults(Settings &s) {
  memset(&s, 0, sizeof(s));
  s.wifiSsid[0] = 0;
  s.wifiPass[0] = 0;
  strlcpy(s.host, DP_HOSTNAME_DEFAULT, sizeof(s.host));
  s.lat = DEF_LAT;
  s.lon = DEF_LON;
  s.radiusM = DEF_RADIUS_M;
  s.brightness = DEF_BRIGHTNESS;
  s.invert = true;   // this CYD panel is normally-white: needs inversion for a dark board
  s.bgr = true;      // this CYD panel needs the BGR colour order
}

void settingsToJson(const Settings &s, JsonObject root) {
  root["wifiSsid"] = s.wifiSsid;
  root["wifiPass"] = s.wifiPass;
  root["host"] = s.host;
  root["lat"] = s.lat;
  root["lon"] = s.lon;
  root["radiusM"] = s.radiusM;
  root["brightness"] = s.brightness;
  root["invert"] = s.invert;
  root["bgr"] = s.bgr;
}

bool settingsLoad(Settings &s) {
  settingsDefaults(s);
  Preferences p;
  if (!p.begin(NVS_NS, true)) return false;
  String json = p.getString(NVS_KEY, "");
  p.end();
  if (json.length() == 0) return false;

  JsonDocument doc;
  if (deserializeJson(doc, json) || !doc.is<JsonObject>()) return false;
  JsonObjectConst o = doc.as<JsonObjectConst>();
  settingsApplyPatch(s, o);
  return true;
}

bool settingsSave(const Settings &s) {
  JsonDocument doc;
  settingsToJson(s, doc.to<JsonObject>());
  String out;
  serializeJson(doc, out);
  Preferences p;
  if (!p.begin(NVS_NS, false)) return false;
  bool ok = p.putString(NVS_KEY, out) == out.length();
  p.end();
  return ok;
}

// ---- patch helpers ----------------------------------------------------------
static void copyStr(char *dst, size_t cap, const char *src) {
  if (!src) return;
  strlcpy(dst, src, cap);
}

static void sanitizeHost(char *host, size_t cap) {
  char tmp[32];
  size_t n = 0;
  for (size_t i = 0; host[i] && n < sizeof(tmp) - 1; ++i) {
    char c = host[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') tmp[n++] = c;
  }
  tmp[n] = 0;
  if (n == 0) strlcpy(tmp, DP_HOSTNAME_DEFAULT, sizeof(tmp));
  strlcpy(host, tmp, cap);
}

void settingsApplyPatch(Settings &s, JsonObjectConst o) {
  // ---- Wi-Fi ---------------------------------------------------------------
  char oldSsid[33];
  strlcpy(oldSsid, s.wifiSsid, sizeof(oldSsid));
  bool ssidGiven = o["wifiSsid"].is<const char *>();
  if (ssidGiven) {
    const char *ssid = o["wifiSsid"] | "";
    if (strlen(ssid) > 0) copyStr(s.wifiSsid, sizeof(s.wifiSsid), ssid);
    else if (o["clearWifi"] | false) s.wifiSsid[0] = 0;
  }
  if (o["clearWifi"] | false) {
    s.wifiSsid[0] = 0;
    s.wifiPass[0] = 0;
  } else if (o["wifiPass"].is<const char *>()) {
    const char *pass = o["wifiPass"] | "";
    if (pass[0]) copyStr(s.wifiPass, sizeof(s.wifiPass), pass);
    else if (strcmp(oldSsid, s.wifiSsid) != 0) s.wifiPass[0] = 0;  // new open network
  }

  // ---- device --------------------------------------------------------------
  if (o["host"].is<const char *>()) copyStr(s.host, sizeof(s.host), o["host"] | "");
  sanitizeHost(s.host, sizeof(s.host));

  // ---- location ------------------------------------------------------------
  if (o["lat"].is<float>() || o["lat"].is<int>() || o["lat"].is<double>())
    s.lat = constrain(o["lat"].as<float>(), -90.0f, 90.0f);
  if (o["lon"].is<float>() || o["lon"].is<int>() || o["lon"].is<double>())
    s.lon = constrain(o["lon"].as<float>(), -180.0f, 180.0f);
  if (o["radiusM"].is<int>()) {
    s.radiusM = (uint16_t)constrain((int)o["radiusM"], MIN_RADIUS_M, MAX_RADIUS_M);
  }

  // ---- display -------------------------------------------------------------
  if (o["brightness"].is<int>()) s.brightness = (uint8_t)constrain((int)o["brightness"], 0, 100);
  if (o["invert"].is<bool>()) s.invert = o["invert"].as<bool>();
  if (o["bgr"].is<bool>()) s.bgr = o["bgr"].as<bool>();
}
