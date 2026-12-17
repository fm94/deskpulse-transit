// Live Vienna public transport data.
//
//  * Wiener Linien OGD realtime:  https://www.wienerlinien.at/ogd_realtime/monitor?rbl=..
//    One request covers every nearby stop (all platforms/directions).
//  * Stop directory (RBL list with coordinates):
//    https://www.wienerlinien.at/ogd_realtime/doku/ogd/wienerlinien-ogd-haltepunkte.csv
//    Streamed (337 KB) to find the RBLs nearest to the configured location.
//  * OEBB HAFAS (Scotty) mgate JSON API for S-Bahn / regional / long-distance
//    rail at the nearest OEBB station: LocGeoPos + StationBoard.
#include "transit.h"
#include "config.h"
#include "certs.h"
#include "state.h"
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Preferences.h>
#include <time.h>
#include <math.h>
#include <string.h>
#include <ctype.h>
#include <stdlib.h>

// ---------------------------------------------------------------------------
// Module state (owned by the net task; portal search claims g_busy too)
// ---------------------------------------------------------------------------
static volatile bool g_busy = false;

struct StopRec {
  uint32_t rbl;
  uint16_t dist;
  float    lat, lon;
  char     name[40];
};

static StopRec g_stops[MAX_RBL];
static int      g_stopCount = 0;
static char     g_stopName[44] = "";
static uint32_t g_locHash = 0;
static uint32_t g_stopsAtEpoch = 0;
static bool     g_discDone = false;

static char     g_railLid[128] = "";
static char     g_railStation[48] = "";
static uint32_t g_railHash = 0;
static bool     g_railFound = false;

static Departure g_wlRows[32];
static int       g_wlRowCount = 0;
static Departure g_railRows[16];
static int       g_railRowCount = 0;

static uint32_t g_dueStops = 0, g_dueWl = 0, g_dueRail = 0;
static uint8_t  g_forceMask = 0;
static uint32_t g_wlBackoff = WL_MIN_BACKOFF_MS;
static int      g_lastHttpWl = 0, g_lastHttpRail = 0;
static bool     g_wlOkEver = false, g_railOkEver = false;
static uint32_t g_lastOkMs = 0;
static bool     g_wlError = false;
static char     g_msg[80] = "";
static char     g_railDbg[150] = "";
static uint32_t g_lastDiscTryMs = 0;
static bool     g_started = false;

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------
static uint32_t fnv1a(const char *s) {
  uint32_t h = 2166136261u;
  while (s && *s) { h ^= (uint8_t)*s++; h *= 16777619u; }
  return h;
}

static void makeLocHash(const Settings &s, uint32_t &h) {
  char key[48];
  snprintf(key, sizeof(key), "%.4f,%.4f,%u", s.lat, s.lon, (unsigned)s.radiusM);
  h = fnv1a(key);
}

static bool due(uint32_t deadline, uint32_t now) {
  return (int32_t)(now - deadline) >= 0;
}

static void trimInPlace(char *s) {
  char *p = s;
  while (*p == ' ' || *p == '\t') p++;
  if (p != s) memmove(s, p, strlen(p) + 1);
  int n = (int)strlen(s);
  while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r')) s[--n] = 0;
}

// "Stephansplatz U" -> "Stephansplatz", "Westbahnhof S U" -> "Westbahnhof"
static void cleanStopName(const char *src, char *dst, size_t cap) {
  strlcpy(dst, src ? src : "", cap);
  trimInPlace(dst);
  for (;;) {
    int n = (int)strlen(dst);
    if (n > 2 && dst[n - 2] == ' ' && (dst[n - 1] == 'U' || dst[n - 1] == 'S')) {
      dst[n - 2] = 0;
      trimInPlace(dst);
      continue;
    }
    break;
  }
}

static void cleanRailStationName(const char *src, char *dst, size_t cap) {
  strlcpy(dst, src ? src : "", cap);
  trimInPlace(dst);
  // drop trailing " Bahnhof" / " Bhf."
  const char *suf[] = {" Bahnhof", " Bhf.", " Hbf"};
  for (const char *sf : suf) {
    size_t n = strlen(dst), m = strlen(sf);
    if (n > m && strcasecmp(dst + n - m, sf) == 0) { dst[n - m] = 0; break; }
  }
  if (strncmp(dst, "Wien ", 5) == 0 && strlen(dst) > 5) memmove(dst, dst + 5, strlen(dst + 5) + 1);
  trimInPlace(dst);
}

static bool containsCI(const char *hay, const char *needle) {
  if (!needle[0]) return false;
  size_t nl = strlen(needle);
  for (const char *p = hay; *p; ++p) {
    size_t i = 0;
    while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
    if (i == nl) return true;
  }
  return false;
}

static bool sameKey(const Departure &a, const Departure &b) {
  return strcasecmp(a.line, b.line) == 0 && strcasecmp(a.towards, b.towards) == 0;
}

static void addUnique(Departure *arr, int *n, int cap, const Departure &d) {
  for (int i = 0; i < *n; i++) if (sameKey(arr[i], d)) return;
  if (*n >= cap) return;
  arr[(*n)++] = d;
}

static int hmsToSec(const char *s) {
  if (!s) return -1;
  size_t len = strlen(s);
  if (len < 4) return -1;
  auto d2 = [](const char *p) {
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') return -1;
    return (p[0] - '0') * 10 + (p[1] - '0');
  };
  int hh = d2(s), mm = d2(s + 2), ss = (len >= 6) ? d2(s + 4) : 0;
  if (hh < 0 || mm < 0 || ss < 0) return -1;
  return hh * 3600 + mm * 60 + ss;
}

// Parse "2026-12-17T21:52:30.000+0100" (local Vienna time) into minutes from now.
static int countdownFromIso(const char *iso) {
  if (!iso) return -1;
  int Y, Mo, D, h, mi, se;
  if (sscanf(iso, "%d-%d-%dT%d:%d:%d", &Y, &Mo, &D, &h, &mi, &se) != 6) return -1;
  struct tm t;
  memset(&t, 0, sizeof(t));
  t.tm_year = Y - 1900; t.tm_mon = Mo - 1; t.tm_mday = D;
  t.tm_hour = h; t.tm_min = mi; t.tm_sec = se; t.tm_isdst = -1;
  time_t ts = mktime(&t);
  time_t now = time(nullptr);
  if (ts < 1700000000 || now < 1700000000) return -1;
  long diff = (long)(ts - now);
  if (diff < -30) return 0;
  return (int)(diff / 60);
}

static uint8_t kindFromWlType(const char *type) {
  if (!type) return DEP_BUS;
  if (strcmp(type, "ptMetro") == 0) return DEP_METRO;
  if (strcmp(type, "ptTram") == 0) return DEP_TRAM;
  if (strncmp(type, "ptBus", 5) == 0) return DEP_BUS;
  return DEP_BUS;
}

// ---------------------------------------------------------------------------
// HTTP helpers (streaming JSON parse with ArduinoJson filters)
// ---------------------------------------------------------------------------
// WiFiClient::read() returns -1 as soon as no byte is buffered, which makes
// ArduinoJson see a premature EOF (IncompleteInput). This Stream blocks until
// data arrives, the peer closes, or an idle timeout expires.
class TimedStream : public Stream {
 public:
  TimedStream(WiFiClient *c, uint32_t idleMs) : c_(c), idleMs_(idleMs) {}
  int read() override {
    uint32_t t0 = millis();
    while (!c_->available()) {
      if (!c_->connected()) return -1;
      if (millis() - t0 > idleMs_) return -1;
      delay(1);
    }
    return c_->read();
  }
  int peek() override {
    uint32_t t0 = millis();
    while (!c_->available()) {
      if (!c_->connected()) return -1;
      if (millis() - t0 > idleMs_) return -1;
      delay(1);
    }
    return c_->peek();
  }
  int available() override { return c_->available(); }
  void flush() override {}
  size_t write(uint8_t) override { return 0; }
 private:
  WiFiClient *c_;
  uint32_t idleMs_;
};

static bool httpGetJson(const char *url, const char *ca, JsonDocument &flt,
                        JsonDocument &doc, int &code) {
  code = 0;
  WiFiClientSecure client;
  client.setCACert(ca);
  HTTPClient http;
  http.setTimeout(15000);
  http.useHTTP10(true);
  http.setUserAgent(USER_AGENT);
  http.begin(client, url);
  int c = http.GET();
  code = c;
  if (c != 200) { http.end(); return false; }
  TimedStream ts(http.getStreamPtr(), 10000);
  DeserializationError err = deserializeJson(doc, ts, DeserializationOption::Filter(flt), DeserializationOption::NestingLimit(16));
  http.end();
  if (err) { code = -((int)err.code()); Serial.printf("[transit] GET parse error %s\n", err.c_str()); return false; }
  return true;
}

static bool httpPostJson(const char *url, const char *ca, const String &body,
                         JsonDocument &flt, JsonDocument &doc, int &code) {
  code = 0;
  WiFiClientSecure client;
  client.setCACert(ca);
  HTTPClient http;
  http.setTimeout(20000);
  http.useHTTP10(true);
  http.setUserAgent(USER_AGENT);
  http.begin(client, url);
  http.addHeader("Content-Type", "application/json");
  int c = http.POST(body);
  code = c;
  if (c != 200) { http.end(); return false; }
  TimedStream ts(http.getStreamPtr(), 10000);
  DeserializationError err = deserializeJson(doc, ts, DeserializationOption::Filter(flt), DeserializationOption::NestingLimit(16));
  http.end();
  if (err) { code = -((int)err.code()); Serial.printf("[transit] POST parse error %s\n", err.c_str()); return false; }
  return true;
}

// Split a semicolon-separated CSV line in place (quoted fields allowed).
static int splitSemi(char *line, char **fields, int maxFields) {
  int n = 0;
  char *p = line;
  while (n < maxFields) {
    fields[n] = p;
    char *out = p;
    bool inQ = false;
    while (*p) {
      char c = *p;
      if (inQ) {
        if (c == '"') {
          if (p[1] == '"') { *out++ = '"'; p += 2; continue; }
          inQ = false; p++; continue;
        }
        *out++ = c; p++;
      } else {
        if (c == '"') { inQ = true; p++; continue; }
        if (c == ';' || c == '\r' || c == '\n') break;
        *out++ = c; p++;
      }
    }
    char term = *p;
    *out = 0;
    n++;
    if (term == ';') { p++; continue; }
    break;
  }
  return n;
}

// Stream a CSV over HTTPS line by line.
static bool streamCsv(const char *url, const char *ca, void (*onLine)(char *line, void *ctx), void *ctx) {
  WiFiClientSecure client;
  client.setCACert(ca);
  HTTPClient http;
  http.setTimeout(15000);
  http.useHTTP10(true);
  http.setUserAgent(USER_AGENT);
  http.begin(client, url);
  int code = http.GET();
  if (code != 200) { http.end(); return false; }
  WiFiClient *st = http.getStreamPtr();
  uint8_t buf[512];
  char line[300];
  int ll = 0;
  bool any = false;
  uint32_t t0 = millis();
  while (millis() - t0 < 30000) {
    int avail = st->available();
    if (avail <= 0) {
      if (!st->connected()) break;
      delay(2);
      continue;
    }
    int want = avail > (int)sizeof(buf) ? (int)sizeof(buf) : avail;
    int n = st->read(buf, want);
    if (n <= 0) break;
    any = true;
    for (int i = 0; i < n; i++) {
      char c = (char)buf[i];
      if (c == '\r') continue;
      if (c == '\n') {
        line[ll] = 0;
        onLine(line, ctx);
        ll = 0;
      } else if (ll < (int)sizeof(line) - 1) {
        line[ll++] = c;
      }
    }
  }
  if (ll > 0) { line[ll] = 0; onLine(line, ctx); }
  http.end();
  return any;
}

// ---------------------------------------------------------------------------
// Stop discovery (Wiener Linien haltepunkte.csv -> nearest RBLs)
// ---------------------------------------------------------------------------
struct DiscCtx {
  float    lat, lon;
  uint16_t radius;
  StopRec *arr;
  int     *count;
};

static void discLine(char *line, void *vctx) {
  DiscCtx *c = (DiscCtx *)vctx;
  char *f[8];
  int n = splitSemi(line, f, 8);
  if (n < 7) return;
  if (!isdigit((unsigned char)f[0][0])) return;   // header row
  uint32_t rbl = (uint32_t)strtoul(f[0], nullptr, 10);
  float lon = strtof(f[5], nullptr);
  float lat = strtof(f[6], nullptr);
  if (rbl < 1 || rbl > 20000) return;
  if (lat < 47.9f || lat > 48.6f || lon < 15.9f || lon > 16.7f) return;
  char nm[40];
  cleanStopName(f[2], nm, sizeof(nm));
  if (!nm[0]) return;

  float dy = (lat - c->lat) * 111320.0f;
  float dx = (lon - c->lon) * 111320.0f * cosf(c->lat * 0.0174533f);
  float distf = sqrtf(dx * dx + dy * dy);
  if (distf > (float)c->radius) return;
  uint16_t dist = (uint16_t)lroundf(distf);

  int cnt = *c->count;
  for (int i = 0; i < cnt; i++) if (c->arr[i].rbl == rbl) return;   // duplicate row
  int pos;
  if (cnt < MAX_RBL) { pos = cnt; *c->count = cnt + 1; }
  else if (dist < c->arr[cnt - 1].dist) pos = MAX_RBL - 1;
  else return;
  while (pos > 0 && dist < c->arr[pos - 1].dist) { c->arr[pos] = c->arr[pos - 1]; pos--; }
  StopRec &r = c->arr[pos];
  r.rbl = rbl; r.dist = dist; r.lat = lat; r.lon = lon;
  strlcpy(r.name, nm, sizeof(r.name));
}

static void saveStopsCache() {
  JsonDocument doc;
  doc["h"] = g_locHash;
  doc["at"] = g_stopsAtEpoch;
  doc["n"] = g_stopName;
  doc["r"] = g_railStation;
  doc["rl"] = g_railLid;
  JsonArray a = doc["s"].to<JsonArray>();
  for (int i = 0; i < g_stopCount; i++) {
    JsonArray e = a.add<JsonArray>();
    e.add(g_stops[i].rbl);
    e.add(g_stops[i].name);
    e.add((int32_t)lroundf(g_stops[i].lat * 1e5f));
    e.add((int32_t)lroundf(g_stops[i].lon * 1e5f));
  }
  String out;
  serializeJson(doc, out);
  Preferences p;
  if (p.begin("deskpulse", false)) { p.putString("stops", out); p.end(); }
}

static void loadStopsCache() {
  Preferences p;
  if (!p.begin("deskpulse", true)) return;
  String in = p.getString("stops", "");
  p.end();
  if (!in.length()) return;
  JsonDocument doc;
  if (deserializeJson(doc, in)) return;
  g_locHash = doc["h"] | 0;
  g_stopsAtEpoch = doc["at"] | 0;
  strlcpy(g_stopName, doc["n"] | "", sizeof(g_stopName));
  strlcpy(g_railStation, doc["r"] | "", sizeof(g_railStation));
  strlcpy(g_railLid, doc["rl"] | "", sizeof(g_railLid));
  g_railFound = g_railLid[0] != 0;
  g_railHash = g_railFound ? g_locHash : 0;
  g_stopCount = 0;
  JsonArray a = doc["s"].as<JsonArray>();
  for (JsonArray e : a) {
    if (g_stopCount >= MAX_RBL) break;
    StopRec &r = g_stops[g_stopCount++];
    r.rbl = e[0] | 0;
    strlcpy(r.name, e[1] | "", sizeof(r.name));
    r.lat = (float)(e[2] | 0) / 1e5f;
    r.lon = (float)(e[3] | 0) / 1e5f;
    r.dist = 0;
  }
}

static bool discoverStops(const Settings &s, uint32_t curHash) {
  StopRec tmp[MAX_RBL];
  int count = 0;
  DiscCtx ctx{s.lat, s.lon, s.radiusM, tmp, &count};
  if (!streamCsv(WL_STOPS_URL, CA_WL, discLine, &ctx)) return false;

  g_stopCount = count;
  memcpy(g_stops, tmp, sizeof(StopRec) * count);
  if (count > 0) strlcpy(g_stopName, g_stops[0].name, sizeof(g_stopName));
  else g_stopName[0] = 0;
  g_locHash = curHash;
  g_stopsAtEpoch = (time(nullptr) > 1700000000) ? (uint32_t)time(nullptr) : 0;
  g_discDone = true;
  saveStopsCache();
  return true;
}

// ---------------------------------------------------------------------------
// Wiener Linien realtime monitor
// ---------------------------------------------------------------------------
static void setWienFilter(JsonDocument &flt) {
  flt["message"]["messageCode"] = true;
  flt["message"]["value"] = true;
  flt["data"]["monitors"][0]["locationStop"]["properties"]["title"] = true;
  flt["data"]["monitors"][0]["locationStop"]["properties"]["attributes"]["rbl"] = true;
  flt["data"]["monitors"][0]["lines"][0]["name"] = true;
  flt["data"]["monitors"][0]["lines"][0]["towards"] = true;
  flt["data"]["monitors"][0]["lines"][0]["platform"] = true;
  flt["data"]["monitors"][0]["lines"][0]["type"] = true;
  flt["data"]["monitors"][0]["lines"][0]["departures"]["departure"][0]["departureTime"]["countdown"] = true;
  flt["data"]["monitors"][0]["lines"][0]["departures"]["departure"][0]["departureTime"]["timeReal"] = true;
  flt["data"]["monitors"][0]["lines"][0]["departures"]["departure"][0]["departureTime"]["timePlanned"] = true;
}

// returns 1 ok, 2 rate limited, 0 error
static int fetchWien() {
  if (g_stopCount == 0) return 0;
  String url = WL_MONITOR_URL;
  for (int i = 0; i < g_stopCount; i++) {
    if (i) url += ",";
    url += String((unsigned long)g_stops[i].rbl);
  }
  JsonDocument flt;
  setWienFilter(flt);
  JsonDocument doc;
  int code = 0;
  bool ok = httpGetJson(url.c_str(), CA_WL, flt, doc, code);
  g_lastHttpWl = code;
  if (!ok) return 0;

  int mc = doc["message"]["messageCode"] | 0;
  if (mc != 1) {
    const char *val = doc["message"]["value"] | "";
    Serial.printf("[transit] WL message %d: %s\n", mc, val);
    if (mc == 316 || strstr(val, "limit")) return 2;
    return 0;
  }

  Departure tmp[32];
  int tn = 0;
  JsonArray monitors = doc["data"]["monitors"].as<JsonArray>();
  // process stops nearest-first so a line/direction at a nearer stop wins
  for (int si = 0; si < g_stopCount; si++) {
    for (JsonObject m : monitors) {
      uint32_t mrbl = (uint32_t)(m["locationStop"]["properties"]["attributes"]["rbl"] | 0);
      if (mrbl != g_stops[si].rbl) continue;
      for (JsonObject l : m["lines"].as<JsonArray>()) {
        const char *name = l["name"] | "";
        const char *towards = l["towards"] | "";
        const char *platform = l["platform"] | "";
        const char *type = l["type"] | "";
        if (!name[0] || !towards[0]) continue;
        JsonArray deps = l["departures"]["departure"].as<JsonArray>();
        if (deps.isNull() || deps.size() == 0) continue;
        JsonObject d0 = deps[0];
        int cd = d0["departureTime"]["countdown"] | -1;
        if (cd < 0) {
          const char *tr = d0["departureTime"]["timeReal"] | "";
          const char *tp = d0["departureTime"]["timePlanned"] | "";
          cd = countdownFromIso(tr[0] ? tr : tp);
        }
        if (cd < 0 || cd > 240) continue;
        Departure dep;
        memset(&dep, 0, sizeof(dep));
        strlcpy(dep.line, name, sizeof(dep.line));
        strlcpy(dep.towards, towards, sizeof(dep.towards));
        strlcpy(dep.platform, platform, sizeof(dep.platform));
        dep.countdown = (int16_t)cd;
        dep.kind = kindFromWlType(type);
        addUnique(tmp, &tn, 32, dep);
      }
    }
  }
  g_wlRowCount = tn;
  memcpy(g_wlRows, tmp, sizeof(Departure) * tn);
  g_wlOkEver = true;
  g_lastOkMs = millis();
  return 1;
}

// ---------------------------------------------------------------------------
// OEBB HAFAS: nearest rail station + station board
// ---------------------------------------------------------------------------
static bool railDiscover(const Settings &s, uint32_t curHash) {
  int rad = (int)s.radiusM + RAIL_RADIUS_SLACK;
  if (rad > 1000) rad = 1000;
  long x = lroundf(s.lon * 1e6f), y = lroundf(s.lat * 1e6f);
  char payload[512];
  snprintf(payload, sizeof(payload),
    "{\"id\":\"1\",\"ver\":\"1.67\",\"lang\":\"deu\",\"auth\":{\"type\":\"AID\",\"aid\":\"%s\"},"
    "\"client\":{\"id\":\"OEBB\",\"type\":\"WEB\",\"name\":\"webapp\",\"l\":\"vs_webapp\"},\"formatted\":false,"
    "\"svcReqL\":[{\"meth\":\"LocGeoPos\",\"req\":{\"ring\":{\"cCrd\":{\"x\":%ld,\"y\":%ld},\"maxDist\":%d,\"minDist\":0},"
    "\"getStops\":true,\"getPOIs\":false,\"maxLoc\":40}}]}",
    OEBB_AID, x, y, rad);

  JsonDocument flt;
  flt["err"] = true;
  flt["svcResL"][0]["res"]["locL"][0]["name"] = true;
  flt["svcResL"][0]["res"]["locL"][0]["lid"] = true;
  flt["svcResL"][0]["res"]["locL"][0]["pCls"] = true;
  flt["svcResL"][0]["res"]["locL"][0]["crd"]["x"] = true;
  flt["svcResL"][0]["res"]["locL"][0]["crd"]["y"] = true;
  JsonDocument doc;
  int code = 0;
  bool ok = httpPostJson(OEBB_MGATE_URL, CA_OEBB, String(payload), flt, doc, code);
  g_lastHttpRail = code;
  if (!ok) return false;
  if (strcmp(doc["err"] | "", "OK") != 0) return false;

  float bestD = 1e9f;
  char bestName[48] = "", bestLid[128] = "";
  JsonArray locs = doc["svcResL"][0]["res"]["locL"].as<JsonArray>();
  for (JsonObject l : locs) {
    int pcls = l["pCls"] | 0;
    if (!(pcls & 4157)) continue;          // rail products (ICE..S-Bahn, private rail)
    const char *nm = l["name"] | "";
    const char *lid = l["lid"] | "";
    float lon = (float)(l["crd"]["x"] | 0) / 1e6f;
    float lat = (float)(l["crd"]["y"] | 0) / 1e6f;
    if (!nm[0] || !lid[0]) continue;
    float dy = (lat - s.lat) * 111320.0f;
    float dx = (lon - s.lon) * 111320.0f * cosf(s.lat * 0.0174533f);
    float dist = sqrtf(dx * dx + dy * dy);
    if (dist > (float)rad) continue;
    if (dist < bestD) {
      bestD = dist;
      cleanRailStationName(nm, bestName, sizeof(bestName));
      strlcpy(bestLid, lid, sizeof(bestLid));
    }
  }
  g_railHash = curHash;
  g_railFound = bestLid[0] != 0;
  snprintf(g_railDbg, sizeof(g_railDbg), "locgeo code=%d found=%d %s", code, g_railFound ? 1 : 0, bestName);
  strlcpy(g_railLid, bestLid, sizeof(g_railLid));
  strlcpy(g_railStation, bestName, sizeof(g_railStation));
  saveStopsCache();
  Serial.printf("[transit] rail station: %s (%s)\n", g_railStation, g_railFound ? "found" : "none");
  return true;
}

static bool isRailClass(int cls) {
  return cls == 1 || cls == 2 || cls == 4 || cls == 8 || cls == 16 || cls == 32 || cls == 4096;
}

static void cleanRailLine(const char *src, char *dst, size_t cap) {
  strlcpy(dst, src ? src : "", cap);
  char *p = strstr(dst, " (");
  if (p) *p = 0;
  trimInPlace(dst);
  if (dst[0] == 'S' && dst[1] == ' ') memmove(dst + 1, dst + 2, strlen(dst + 2) + 1);  // "S 80" -> "S80"
}

// returns 1 ok, 0 error
static int fetchRailBoard() {
  if (!g_railFound) return 0;
  time_t nowT = time(nullptr);
  if (nowT < 1700000000) return 0;
  struct tm lt;
  localtime_r(&nowT, &lt);
  char date[12], tms[10];
  strftime(date, sizeof(date), "%Y%m%d", &lt);
  strftime(tms, sizeof(tms), "%H%M%S", &lt);

  String body;
  body.reserve(512 + strlen(g_railLid));
  body = "{\"id\":\"1\",\"ver\":\"1.67\",\"lang\":\"deu\",\"auth\":{\"type\":\"AID\",\"aid\":\"";
  body += OEBB_AID;
  body += "\"},\"client\":{\"id\":\"OEBB\",\"type\":\"WEB\",\"name\":\"webapp\",\"l\":\"vs_webapp\"},\"formatted\":false,\"svcReqL\":[{\"meth\":\"StationBoard\",\"req\":{\"stbLoc\":{\"lid\":\"";
  body += g_railLid;
  body += "\",\"type\":\"S\"},\"date\":\"";
  body += date;
  body += "\",\"time\":\"";
  body += tms;
  body += "\",\"type\":\"DEP\",\"maxJny\":30}}]}";

  JsonDocument flt;
  flt["err"] = true;
  flt["svcResL"][0]["res"]["jnyL"][0]["prodX"] = true;
  flt["svcResL"][0]["res"]["jnyL"][0]["dirTxt"] = true;
  flt["svcResL"][0]["res"]["jnyL"][0]["isCncl"] = true;
  flt["svcResL"][0]["res"]["jnyL"][0]["stbStop"]["dTimeS"] = true;
  flt["svcResL"][0]["res"]["jnyL"][0]["stbStop"]["dTimeR"] = true;
  flt["svcResL"][0]["res"]["jnyL"][0]["stbStop"]["dPltfS"]["txt"] = true;
  flt["svcResL"][0]["res"]["common"]["prodL"][0]["name"] = true;
  flt["svcResL"][0]["res"]["common"]["prodL"][0]["cls"] = true;

  JsonDocument doc;
  int code = 0;
  bool ok = httpPostJson(OEBB_MGATE_URL, CA_OEBB, body, flt, doc, code);
  g_lastHttpRail = code;
  JsonArray prods = doc["svcResL"][0]["res"]["common"]["prodL"].as<JsonArray>();
  JsonArray jl = doc["svcResL"][0]["res"]["jnyL"].as<JsonArray>();
  snprintf(g_railDbg, sizeof(g_railDbg), "board ok=%d code=%d err=%s prods=%u jny=%u", ok ? 1 : 0, code, doc["err"] | "?", (unsigned)prods.size(), (unsigned)jl.size());
  if (!ok) return 0;
  if (strcmp(doc["err"] | "", "OK") != 0) return 0;

  int nowSec = lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
  Departure tmp[16];
  int tn = 0;
  int nPx = 0, nCls = 0, nName = 0, nDir = 0, nCn = 0, nTime = 0;
  char sDs[12] = "", sDr[12] = ""; int sDep = -2;
  for (JsonObject j : jl) {
    int px = j["prodX"] | -1;
    if (px < 0 || px >= (int)prods.size()) continue;
    nPx++;
    JsonObject p = prods[px];
    if (!isRailClass(p["cls"] | 0)) continue;
    nCls++;
    const char *rawName = p["name"] | "";
    if (!rawName[0] || strncmp(rawName, "Bus ", 4) == 0) continue;
    nName++;
    const char *dir = j["dirTxt"] | "";
    if (!dir[0]) continue;
    nDir++;
    if (j["isCncl"] | false) continue;
    nCn++;
    const char *ds = j["stbStop"]["dTimeS"] | "";
    const char *dr = j["stbStop"]["dTimeR"] | "";
    int depSec = hmsToSec((dr && dr[0]) ? dr : ds);
    if (nCn == 1) { strlcpy(sDs, ds, sizeof(sDs)); strlcpy(sDr, dr, sizeof(sDr)); sDep = depSec; }
    if (depSec < 0) continue;
    int diff = depSec - nowSec;
    if (diff < -30) {
      if (diff < -43200) diff += 86400;   // after midnight
      else continue;
    }
    if (diff > 4 * 3600) continue;
    nTime++;
    int cd = diff <= 0 ? 0 : diff / 60;
    Departure dep;
    memset(&dep, 0, sizeof(dep));
    cleanRailLine(rawName, dep.line, sizeof(dep.line));
    if (!dep.line[0]) continue;
    strlcpy(dep.towards, dir, sizeof(dep.towards));
    const char *plat = j["stbStop"]["dPltfS"]["txt"] | "";
    strlcpy(dep.platform, plat, sizeof(dep.platform));
    dep.countdown = (int16_t)cd;
    dep.kind = DEP_RAIL;
    addUnique(tmp, &tn, 16, dep);
  }
  g_railRowCount = tn;
  memcpy(g_railRows, tmp, sizeof(Departure) * tn);
  g_railOkEver = true;
  g_lastOkMs = millis();
  snprintf(g_railDbg + strlen(g_railDbg), sizeof(g_railDbg) - strlen(g_railDbg),
           " kept=%d cls=%d cn=%d tm=%d now=%d ds=%s dr=%s dep=%d",
           tn, nCls, nCn, nTime, nowSec, sDs, sDr, sDep);
  return 1;
}

// ---------------------------------------------------------------------------
// Merge + publish
// ---------------------------------------------------------------------------
static void rebuildPublished() {
  Departure all[48];
  int n = 0;
  for (int i = 0; i < g_wlRowCount && n < 48; i++) addUnique(all, &n, 48, g_wlRows[i]);
  for (int i = 0; i < g_railRowCount && n < 48; i++) addUnique(all, &n, 48, g_railRows[i]);
  // insertion sort by countdown, then line name
  for (int i = 1; i < n; i++) {
    Departure key = all[i];
    int j = i - 1;
    while (j >= 0 && (all[j].countdown > key.countdown ||
                      (all[j].countdown == key.countdown && strcmp(all[j].line, key.line) > 0))) {
      all[j + 1] = all[j];
      j--;
    }
    all[j + 1] = key;
  }

  TransitData d;
  d.clear();
  d.valid = g_wlOkEver || g_railOkEver;
  d.error = g_wlError;
  d.lastHttpWl = g_lastHttpWl;
  d.lastHttpRail = g_lastHttpRail;
  d.lastOkMs = g_lastOkMs;
  d.updatedEpoch = (uint32_t)time(nullptr);
  strlcpy(d.stopName, g_stopName, sizeof(d.stopName));
  strlcpy(d.message, g_msg, sizeof(d.message));
  strlcpy(d.railDebug, g_railDbg, sizeof(d.railDebug));
  strlcpy(d.railStation, g_railStation, sizeof(d.railStation));
  d.rblCount = (uint8_t)g_stopCount;
  d.railCount = g_railFound ? 1 : 0;
  d.wlRows = (uint8_t)g_wlRowCount;
  d.railRows = (uint8_t)g_railRowCount;
  d.rowCount = (uint8_t)(n < MAX_DEP ? n : MAX_DEP);
  for (int i = 0; i < d.rowCount; i++) d.rows[i] = all[i];
  size_t pos = 0;
  d.stopsSummary[0] = 0;
  for (int i = 0; i < g_stopCount; i++) {
    const char *nm = g_stops[i].name;
    bool dup = false;
    for (int j = 0; j < i; j++) if (strcasecmp(g_stops[j].name, nm) == 0) { dup = true; break; }
    if (dup) continue;
    size_t need = strlen(nm) + (pos ? 2 : 0);
    if (pos + need >= sizeof(d.stopsSummary) - 1) break;
    if (pos) { d.stopsSummary[pos++] = ','; d.stopsSummary[pos++] = ' '; d.stopsSummary[pos] = 0; }
    strcpy(d.stopsSummary + pos, nm);
    pos += strlen(nm);
  }
  stateTransitSet(d);
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
void transitBegin() {
  loadStopsCache();
  g_started = false;
}

void transitForce(uint8_t mask) {
  g_forceMask |= mask;
  if (mask & 1) g_dueStops = 0;
  if (mask & 2) g_dueWl = 0;
  if (mask & 4) g_dueRail = 0;
}

void transitService(const Settings &s, bool timeSynced) {
  if (!timeSynced) return;
  uint32_t now = millis();
  uint32_t curHash;
  makeLocHash(s, curHash);

  if (!g_started) {
    g_started = true;
    time_t e = time(nullptr);
    bool cacheOk = g_stopCount > 0 && g_locHash == curHash && e > 1700000000 &&
                   g_stopsAtEpoch > 0 && (uint32_t)e - g_stopsAtEpoch < STOPS_TTL_SEC;
    g_dueWl = 0;
    g_dueRail = 0;
    if (cacheOk) {
      g_dueStops = now + 4000;
      g_discDone = true;
    } else {
      g_dueStops = 0;
    }
    g_railHash = cacheOk ? curHash : 0;
  }

  bool locChanged = (g_locHash != curHash);
  if (locChanged) { g_dueStops = 0; g_dueWl = 0; g_dueRail = 0; }
  if (g_forceMask & 1) g_dueStops = 0;
  if (g_forceMask & 2) g_dueWl = 0;
  if (g_forceMask & 4) g_dueRail = 0;

  if (g_busy) return;

  // ---- stop directory refresh ----
  if (due(g_dueStops, now) && !g_busy) {
    bool forced = (g_forceMask & 1) != 0;
    if (forced || millis() - g_lastDiscTryMs > 20000 || g_lastDiscTryMs == 0) {
      g_busy = true;
      bool ok = discoverStops(s, curHash);
      g_busy = false;
      g_lastDiscTryMs = millis();
      if (ok) {
        g_dueStops = now + STOPS_TTL_SEC * 1000UL;
        g_dueWl = 0;
        g_dueRail = 0;
        g_railHash = 0;
        g_forceMask &= ~(uint8_t)1;
        Serial.printf("[transit] %d stops within %u m, nearest %s\n", g_stopCount, (unsigned)s.radiusM, g_stopName);
        rebuildPublished();
      } else {
        g_dueStops = now + 60000UL;
        if (g_stopCount == 0) {
          strlcpy(g_msg, "Stop directory unreachable", sizeof(g_msg));
          g_wlError = true;
          rebuildPublished();
        }
      }
    }
  }

  // ---- Wiener Linien monitor ----
  if (due(g_dueWl, now) && g_stopCount > 0 && !g_busy) {
    g_busy = true;
    int rc = fetchWien();
    g_busy = false;
    g_forceMask &= ~(uint8_t)2;
    if (rc == 1) {
      g_dueWl = now + WL_POLL_MS;
      g_wlBackoff = WL_MIN_BACKOFF_MS;
      g_wlError = false;
      g_msg[0] = 0;
      Serial.printf("[transit] WL ok: %d departures, heap %u\n", g_wlRowCount, (unsigned)ESP.getFreeHeap());
    } else if (rc == 2) {
      g_wlError = true;
      strlcpy(g_msg, "Wiener Linien query limit – retrying", sizeof(g_msg));
      g_dueWl = now + g_wlBackoff;
      g_wlBackoff = g_wlBackoff * 2 > WL_MAX_BACKOFF_MS ? WL_MAX_BACKOFF_MS : g_wlBackoff * 2;
      Serial.printf("[transit] WL rate limited, next try in %lu s\n", (unsigned long)(g_wlBackoff / 2000));
    } else {
      g_wlError = true;
      strlcpy(g_msg, "Wiener Linien not reachable – retrying", sizeof(g_msg));
      g_dueWl = now + 15000UL;
      Serial.printf("[transit] WL failed (http %d)\n", g_lastHttpWl);
    }
    rebuildPublished();
  }

  // ---- OEBB rail ----
  if (due(g_dueRail, now) && g_discDone && !g_busy) {
    g_busy = true;
    bool ok = true;
    if (g_railHash != curHash || !g_railFound) {
      ok = railDiscover(s, curHash);
    }
    int rc = 0;
    if (ok && g_railFound) rc = fetchRailBoard();
    g_busy = false;
    g_forceMask &= ~(uint8_t)4;
    if (!ok) g_dueRail = now + 60000UL;
    else if (!g_railFound) { g_dueRail = now + 600000UL; g_railRowCount = 0; }
    else g_dueRail = now + (rc ? RAIL_POLL_MS : 45000UL);
    Serial.printf("[transit] rail %s: %d rows\n", rc ? "ok" : "skip/fail", g_railRowCount);
    rebuildPublished();
  }
}

// ---------------------------------------------------------------------------
// Stop search for the web UI
// ---------------------------------------------------------------------------
struct SearchCtx {
  char q[48];
  int  count;
  struct { char name[48]; float lat, lon; } res[12];
};

static void searchLine(char *line, void *vctx) {
  SearchCtx *c = (SearchCtx *)vctx;
  char *f[8];
  int n = splitSemi(line, f, 8);
  if (n < 7) return;
  if (!isdigit((unsigned char)f[0][0])) return;
  if (!containsCI(f[2], c->q)) return;
  float lon = strtof(f[5], nullptr);
  float lat = strtof(f[6], nullptr);
  if (lat < 47.9f || lat > 48.6f || lon < 15.9f || lon > 16.7f) return;
  char nm[48];
  cleanStopName(f[2], nm, sizeof(nm));
  if (!nm[0]) return;
  for (int i = 0; i < c->count; i++) if (strcasecmp(c->res[i].name, nm) == 0) return;
  if (c->count >= 12) return;
  strlcpy(c->res[c->count].name, nm, sizeof(c->res[c->count].name));
  c->res[c->count].lat = lat;
  c->res[c->count].lon = lon;
  c->count++;
}

bool transitSearchStops(const char *query, String &jsonOut) {
  SearchCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  strlcpy(ctx.q, query ? query : "", sizeof(ctx.q));
  trimInPlace(ctx.q);
  if (!ctx.q[0]) { jsonOut = "{\"results\":[]}"; return true; }

  uint32_t t0 = millis();
  while (g_busy && millis() - t0 < 12000) delay(30);
  if (g_busy) return false;
  g_busy = true;
  bool ok = streamCsv(WL_STOPS_URL, CA_WL, searchLine, &ctx);
  g_busy = false;
  if (!ok) return false;

  JsonDocument doc;
  JsonArray arr = doc["results"].to<JsonArray>();
  for (int i = 0; i < ctx.count; i++) {
    JsonObject o = arr.add<JsonObject>();
    o["name"] = ctx.res[i].name;
    o["lat"] = ctx.res[i].lat;
    o["lon"] = ctx.res[i].lon;
  }
  serializeJson(doc, jsonOut);
  return true;
}

void transitDebugDump(Print &out) {
  JsonDocument doc;
  JsonObject r = doc.to<JsonObject>();
  r["locHash"] = g_locHash;
  r["stopsAtEpoch"] = g_stopsAtEpoch;
  r["stopName"] = g_stopName;
  r["stopCount"] = g_stopCount;
  r["railStation"] = g_railStation;
  r["railFound"] = g_railFound;
  r["wlRows"] = g_wlRowCount;
  r["railRows"] = g_railRowCount;
  r["lastHttpWl"] = g_lastHttpWl;
  r["lastHttpRail"] = g_lastHttpRail;
  r["msg"] = g_msg;
  JsonArray a = r["stops"].to<JsonArray>();
  for (int i = 0; i < g_stopCount; i++) {
    JsonObject o = a.add<JsonObject>();
    o["rbl"] = g_stops[i].rbl;
    o["dist"] = g_stops[i].dist;
    o["name"] = g_stops[i].name;
  }
  JsonArray w = r["wl"].to<JsonArray>();
  for (int i = 0; i < g_wlRowCount; i++) {
    JsonObject o = w.add<JsonObject>();
    o["line"] = g_wlRows[i].line;
    o["towards"] = g_wlRows[i].towards;
    o["cd"] = g_wlRows[i].countdown;
    o["plat"] = g_wlRows[i].platform;
  }
  JsonArray t = r["rail"].to<JsonArray>();
  for (int i = 0; i < g_railRowCount; i++) {
    JsonObject o = t.add<JsonObject>();
    o["line"] = g_railRows[i].line;
    o["towards"] = g_railRows[i].towards;
    o["cd"] = g_railRows[i].countdown;
    o["plat"] = g_railRows[i].platform;
  }
  serializeJsonPretty(doc, out);
  out.println();
}
