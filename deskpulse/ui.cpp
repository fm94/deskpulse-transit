// DeskPulse Transit — board renderer for the ESP32-2432S028R (Cheap Yellow Display).
//
// Visual language follows the Viennese station shield: red frame, black screen,
// warm yellow DIN lettering. One departure board page, no carousel.
#include "ui.h"
#include "config.h"
#include "state.h"
#include "net.h"
#include "touch.h"
#include "settings.h"
#include "data.h"
#include "transit.h"
#include "fonts/T_Line.h"
#include "fonts/T_LineS.h"
#include "fonts/T_Min.h"
#include "fonts/T_Dest.h"
#include "fonts/T_DestS.h"
#include "fonts/T_Head.h"
#include "fonts/T_Title.h"
#include <time.h>
#include <stdarg.h>
#include <string.h>

TFT_eSPI tft = TFT_eSPI();

// ---------------------------------------------------------------------------
// Palette + fonts
// ---------------------------------------------------------------------------
static inline constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
static const uint16_t C_RED    = rgb(252, 28, 36);    // Wiener Linien shield red (bright red reads best on this panel)
static const uint16_t C_BLACK  = rgb(0, 0, 0);
static const uint16_t C_YEL    = rgb(255, 214, 0);    // departure display yellow
static const uint16_t C_YELDIM = rgb(104, 88, 0);
static const uint16_t C_WHITE  = rgb(255, 255, 255);

#define F_LINE  (&T_Line)
#define F_LINES (&T_LineS)
#define F_MIN   (&T_Min)
#define F_DEST  (&T_Dest)
#define F_DESTS (&T_DestS)
#define F_HEAD  (&T_Head)
#define F_TITLE (&T_Title)

// Layout
static const int FR        = 6;    // red frame thickness
static const int HDR_CY    = 19;   // header text centre y
static const int HDR_LINE  = 34;   // divider under header
static const int ROWS_Y    = 36;
static const int ROW_H     = 27;
static const int LINE_X    = 14;
static const int LINE_MAXW = 58;
static const int DEST_X    = 78;
static const int DEST_MAXW = 182;
static const int STOP_MAXW = 218;
static const int ALERT_X   = 250;
static const int CLOCK_RX  = LCD_W - FR - 6;   // 308
static const int CLOCK_CLX = 258;
static const int CLOCK_CLW = 52;

// ---------------------------------------------------------------------------
// Text helpers
// ---------------------------------------------------------------------------
static int textW(const GFXfont *font, const char *s) {
  tft.setFreeFont(font);
  return tft.textWidth(s);
}

static void truncToFit(const GFXfont *font, char *buf, int maxW, size_t cap) {
  tft.setFreeFont(font);
  if (tft.textWidth(buf) <= maxW) return;
  int ew = tft.textWidth("..");
  size_t n = strlen(buf);
  while (n > 1) {
    buf[--n] = 0;
    if (tft.textWidth(buf) + ew <= maxW) break;
  }
  strlcat(buf, "..", cap);
}

static void fitText(const GFXfont *font, const char *src, int maxW, char *dst, size_t cap) {
  strlcpy(dst, src ? src : "", cap);
  truncToFit(font, dst, maxW, cap);
}

static void drawText(const GFXfont *font, uint16_t color, uint8_t datum, int x, int y,
                     const char *fmt, ...) {
  char buf[128];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  tft.setFreeFont(font);
  tft.setTextColor(color);
  tft.setTextDatum(datum);
  tft.drawString(buf, x, y);
}

// Two-line wrapper for destination names that do not fit on one line.
static void wrapTwo(const char *txt, int maxW, char *l1, size_t c1, char *l2, size_t c2) {
  int n = (int)strlen(txt);
  int bestFit = -1, bestBal = -1, bestDiff = 1000000;
  for (int i = 1; i < n; i++) {
    if (txt[i] != ' ') continue;
    char a[52];
    int al = i < 51 ? i : 51;
    memcpy(a, txt, al);
    a[al] = 0;
    int w1 = textW(F_DESTS, a);
    if (w1 > maxW) break;
    bestFit = i;
    char rb[52];
    strlcpy(rb, txt + i + 1, sizeof(rb));
    int w2 = textW(F_DESTS, rb);
    if (w2 <= maxW) {
      int dv = abs(w1 - w2);
      if (dv < bestDiff) { bestDiff = dv; bestBal = i; }
    }
  }
  int split = bestBal > 0 ? bestBal : bestFit;
  if (split > 0) {
    int al = split < (int)c1 ? split : (int)c1 - 1;
    memcpy(l1, txt, al);
    l1[al] = 0;
    while (al > 0 && l1[al - 1] == ' ') l1[--al] = 0;
    const char *r = txt + split + 1;
    while (*r == ' ') r++;
    strlcpy(l2, r, c2);
    truncToFit(F_DESTS, l2, maxW, c2);
  } else {
    fitText(F_DESTS, txt, maxW, l1, c1);
    l2[0] = 0;
  }
}

static void drawWrappedCentered(const char *text, const GFXfont *font, uint16_t col,
                                int yStart, int lineH, int maxW, int maxLines) {
  char copy[128];
  strlcpy(copy, text, sizeof(copy));
  char *words[16];
  int wn = 0;
  char *save = copy;
  for (char *tok = strtok_r(copy, " ", &save); tok && wn < 16; tok = strtok_r(nullptr, " ", &save)) {
    words[wn++] = tok;
  }
  int wi = 0, line = 0;
  tft.setFreeFont(font);
  tft.setTextColor(col);
  tft.setTextDatum(MC_DATUM);
  while (wi < wn && line < maxLines) {
    char buf[128];
    buf[0] = 0;
    while (wi < wn) {
      char trial[128];
      strlcpy(trial, buf, sizeof(trial));
      if (buf[0]) strlcat(trial, " ", sizeof(trial));
      strlcat(trial, words[wi], sizeof(trial));
      if (buf[0] && tft.textWidth(trial) > maxW) break;
      strlcpy(buf, trial, sizeof(buf));
      wi++;
    }
    if (line == maxLines - 1 && wi < wn) truncToFit(font, buf, maxW, sizeof(buf));
    tft.drawString(buf, LCD_W / 2, yStart + line * lineH);
    line++;
  }
}

// ---------------------------------------------------------------------------
// Panel mode (colour order / inversion) — this CYD batch needs invert + BGR
// ---------------------------------------------------------------------------
static bool     g_invert = true;
static bool     g_bgr = true;
static uint8_t  g_rotation = 1;
static uint8_t  g_backlight = 0xFF;

static void applyPanelMode() {
  uint8_t mad = (g_rotation == 3) ? 0xE0 : 0x20;   // MX|MY|MV for 180, MV for landscape
  if (g_bgr) mad |= 0x08;                           // BGR colour order bit
  tft.writecommand(0x36);                           // MADCTL
  tft.writedata(mad);
}

static void drawChromeFrame() {
  tft.fillScreen(C_RED);
  tft.fillRect(FR, FR, LCD_W - 2 * FR, LCD_H - 2 * FR, C_BLACK);
}

// ---------------------------------------------------------------------------
// Board rendering
// ---------------------------------------------------------------------------
static char g_clockShown[8] = "";

static void computeClock(char *out, size_t n) {
  time_t nowT = time(nullptr);
  if (nowT > 1700000000) {
    struct tm t;
    localtime_r(&nowT, &t);
    snprintf(out, n, "%02d:%02d", t.tm_hour, t.tm_min);
  } else {
    snprintf(out, n, "--:--");
  }
}

static void drawClockRegion(const char *clk) {
  tft.fillRect(CLOCK_CLX, FR + 1, CLOCK_CLW, HDR_LINE - FR - 1, C_BLACK);
  drawText(F_HEAD, C_YEL, MR_DATUM, CLOCK_RX, HDR_CY, "%s", clk);
}

static void drawHeader(const char *stop, const char *clk, bool alert) {
  char buf[48];
  strlcpy(buf, stop, sizeof(buf));
  const GFXfont *sf = F_HEAD;
  if (textW(sf, buf) > STOP_MAXW) sf = F_DESTS;
  truncToFit(sf, buf, STOP_MAXW, sizeof(buf));
  tft.setFreeFont(sf);
  tft.setTextColor(C_YEL);
  tft.setTextDatum(ML_DATUM);
  tft.drawString(buf, LINE_X, HDR_CY);
  if (alert) {
    drawText(F_HEAD, C_YEL, MR_DATUM, ALERT_X, HDR_CY, "!");
  }
  tft.drawFastHLine(FR + 6, HDR_LINE, LCD_W - 2 * FR - 12, C_YELDIM);
  drawClockRegion(clk);
}

static void drawDestText(const char *txt, int x, int cy, int maxW) {
  if (textW(F_DEST, txt) <= maxW) {
    tft.setFreeFont(F_DEST);
    tft.setTextColor(C_YEL);
    tft.setTextDatum(ML_DATUM);
    tft.drawString(txt, x, cy);
    return;
  }
  if (textW(F_DESTS, txt) <= maxW) {
    tft.setFreeFont(F_DESTS);
    tft.setTextColor(C_YEL);
    tft.setTextDatum(ML_DATUM);
    tft.drawString(txt, x, cy);
    return;
  }
  char l1[52], l2[52];
  wrapTwo(txt, maxW, l1, sizeof(l1), l2, sizeof(l2));
  tft.setFreeFont(F_DESTS);
  tft.setTextColor(C_YEL);
  tft.setTextDatum(ML_DATUM);
  tft.drawString(l1, x, cy - 7);
  if (l2[0]) tft.drawString(l2, x, cy + 7);
}

static void drawRow(int idx, const Departure &d) {
  int cy = ROWS_Y + idx * ROW_H + ROW_H / 2;

  // line label
  char lb[14];
  strlcpy(lb, d.line, sizeof(lb));
  const GFXfont *lf = F_LINE;
  if (textW(lf, lb) > LINE_MAXW) lf = F_LINES;
  truncToFit(lf, lb, LINE_MAXW, sizeof(lb));
  tft.setFreeFont(lf);
  tft.setTextColor(C_YEL);
  tft.setTextDatum(ML_DATUM);
  tft.drawString(lb, LINE_X, cy + 1);

  // destination
  drawDestText(d.towards, DEST_X, cy, DEST_MAXW);

  // minutes
  char mb[8];
  int cd = d.countdown;
  if (cd < 0) cd = 0;
  if (cd > 99) cd = 99;
  snprintf(mb, sizeof(mb), "%d'", cd);
  tft.setFreeFont(F_MIN);
  tft.setTextColor(C_YEL);
  tft.setTextDatum(MR_DATUM);
  tft.drawString(mb, CLOCK_RX, cy + 1);
}

static int  g_pbarY = 140;
static bool g_pulseOn = false;

static void drawPulseBar() {
  int x = 24, w = 272, h = 6, y = g_pbarY;
  int seg = 64;
  int span = w + seg;
  int pos = (int)((millis() / 6) % (2 * span));
  if (pos > span) pos = 2 * span - pos;
  int bx = x + pos - seg;
  int bw = seg;
  if (bx < x) { bw -= (x - bx); bx = x; }
  if (bx + bw > x + w) bw = x + w - bx;
  if (bw < 0) bw = 0;
  tft.drawRect(x - 1, y - 1, w + 2, h + 2, C_YELDIM);
  tft.fillRect(x, y, w, h, C_BLACK);
  if (bw > 0) tft.fillRect(bx, y, bw, h, C_YEL);
}

static void drawBoard(const Settings &s, const TransitData &d) {
  (void)s;
  tft.setRotation(g_rotation);
  drawChromeFrame();
  char clk[8];
  computeClock(clk, sizeof(clk));
  const char *stop = d.stopName[0] ? d.stopName : "Wien";
  drawHeader(stop, clk, d.error && d.rowCount > 0);
  strlcpy(g_clockShown, clk, sizeof(g_clockShown));

  if (d.rowCount > 0) {
    g_pulseOn = false;
    for (int i = 0; i < d.rowCount; i++) drawRow(i, d.rows[i]);
  } else if (d.message[0]) {
    g_pulseOn = false;
    drawWrappedCentered(d.message, F_HEAD, C_YEL, 96, 24, 272, 3);
    drawText(F_DESTS, C_YEL, MC_DATUM, LCD_W / 2, 196, "Tap to retry");
  } else if (d.valid) {
    g_pulseOn = false;
    drawText(F_HEAD, C_YEL, MC_DATUM, LCD_W / 2, 108, "No departures right now");
    drawText(F_DESTS, C_YEL, MC_DATUM, LCD_W / 2, 136, "Tap to refresh");
  } else {
    drawText(F_HEAD, C_YEL, MC_DATUM, LCD_W / 2, 100, "Loading departures");
    g_pbarY = 136;
    drawPulseBar();
    g_pulseOn = true;
  }
}

// ---------------------------------------------------------------------------
// Setup / connecting / online-info cards
// ---------------------------------------------------------------------------
static void drawSplash() {
  tft.setRotation(g_rotation);
  drawChromeFrame();
  drawText(F_TITLE, C_YEL, MC_DATUM, LCD_W / 2, 104, "DeskPulse");
  drawText(F_DESTS, C_YEL, MC_DATUM, LCD_W / 2, 138, "VIENNA DEPARTURES");
}

static void drawSetupScreen(const NetStatus &net) {
  tft.setRotation(g_rotation);
  drawChromeFrame();
  drawText(F_TITLE, C_YEL, ML_DATUM, 22, 44, "DeskPulse");
  drawText(F_DEST, C_YEL, ML_DATUM, 22, 76, "Connect to this Wi-Fi hotspot:");
  char ss[44];
  fitText(F_TITLE, net.apSsid[0] ? net.apSsid : AP_SSID_PREFIX, 276, ss, sizeof(ss));
  drawText(F_TITLE, C_YEL, ML_DATUM, 22, 106, "%s", ss);
  drawText(F_DEST, C_YEL, ML_DATUM, 22, 142, "Then open in your browser:");
  drawText(F_TITLE, C_YEL, ML_DATUM, 22, 170, "http://192.168.4.1");
  if (net.message[0]) {
    char m[96];
    fitText(F_DESTS, net.message, 276, m, sizeof(m));
    drawText(F_DESTS, C_YEL, ML_DATUM, 22, 206, "%s", m);
  } else {
    drawText(F_DESTS, C_YEL, ML_DATUM, 22, 206, "Hotspot stays open until configured");
  }
}

static void drawConnectingScreen(const Settings &s) {
  tft.setRotation(g_rotation);
  drawChromeFrame();
  drawText(F_TITLE, C_YEL, ML_DATUM, 22, 56, "CONNECTING");
  char ss[44];
  fitText(F_HEAD, s.wifiSsid, 272, ss, sizeof(ss));
  drawText(F_HEAD, C_YEL, ML_DATUM, 22, 98, "%s", ss);
  drawText(F_DEST, C_YEL, ML_DATUM, 22, 128, "Joining Wi-Fi, please wait.");
  g_pbarY = 170;
  drawPulseBar();
}

static void drawOnlineInfo(const NetStatus &net) {
  tft.setRotation(g_rotation);
  drawChromeFrame();
  drawText(F_TITLE, C_YEL, ML_DATUM, 22, 48, "YOU'RE ONLINE");
  char url[48], u2[48];
  snprintf(url, sizeof(url), "http://%s", net.ip[0] ? net.ip : "deskpulse.local");
  fitText(F_TITLE, url, 276, u2, sizeof(u2));
  drawText(F_TITLE, C_YEL, ML_DATUM, 22, 92, "%s", u2);
  drawText(F_HEAD, C_YEL, ML_DATUM, 22, 134, "Open the dashboard in your browser");
  drawText(F_DEST, C_YEL, ML_DATUM, 22, 160, "to choose your location and radius.");
  drawText(F_DESTS, C_YEL, ML_DATUM, 22, 208, "Tap to continue - auto in 20 s");
}

static bool g_demo = false;
static bool g_testPattern = false;
static uint32_t g_testPatternMs = 0;

// ---------------------------------------------------------------------------
// Debug colour tools
// ---------------------------------------------------------------------------
static void drawColorBars() {
  tft.setRotation(g_rotation);
  applyPanelMode();
  static const uint16_t cols[8] = {0xF800, 0x07E0, 0x001F, 0xFFFF, 0xFFE0, 0x07FF, 0xF81F, 0x8410};
  static const char *names[8] = {"RED", "GREEN", "BLUE", "WHITE", "YELLOW", "CYAN", "MAGENTA", "GRAY"};
  tft.fillScreen(0x0000);
  for (int i = 0; i < 8; i++) {
    int x = (i % 4) * 80, y = (i / 4) * 120;
    tft.fillRect(x, y, 80, 90, cols[i]);
    tft.fillRect(x, y + 90, 80, 30, 0x0000);
    drawText(F_HEAD, C_WHITE, MC_DATUM, x + 40, y + 105, "%s", names[i]);
  }
}

void uiRunColorCal() {
  tft.fillScreen(0x0000);
  for (int i = 0; i < 16; i++) {
    uint16_t c = (uint16_t)(1u << i);
    tft.fillRect(0, 0, 32, 32, c);
    delay(10);
    uint16_t v = 0;
    tft.readRect(16, 16, 1, 1, &v);
    Serial.printf("CAL %04X %04X\n", c, v);
  }
  Serial.println("CAL_DONE");
}

void uiShowColorBars() {
  g_demo = false;
  g_testPattern = true;
  g_testPatternMs = millis();
  drawColorBars();
}

// ---------------------------------------------------------------------------
// Demo data + state machine
// ---------------------------------------------------------------------------
enum UiState : uint8_t { UI_SPLASH, UI_SETUP, UI_CONNECTING, UI_ONLINE_INFO, UI_MAIN };
static UiState  g_state = UI_SPLASH;
static uint32_t g_stateStart = 0;
static uint32_t g_onlineInfoUntil = 0;
static bool     g_onlineInfoShown = false;
static bool     g_forceRedraw = true;
static uint32_t g_seenSettingsSeq = 0xFFFFFFFF;
static uint32_t g_seenDataSeq = 0xFFFFFFFF;
static uint32_t g_lastTouchPoll = 0;
static uint32_t g_lastPulse = 0;
static uint32_t g_lastSetupCheck = 0;
static char     g_lastSetupMsg[96] = "";
static char     g_lastSetupSsid[36] = "";
static bool     g_touchDown = false;
static int16_t  g_tStartX = 0, g_tStartY = 0, g_tLastX = 0, g_tLastY = 0;
static uint32_t g_tStartMs = 0;

static void makeDemoData(TransitData &d) {
  d.clear();
  d.valid = true;
  d.demo = true;
  strlcpy(d.stopName, "Neubaugasse", sizeof(d.stopName));
  struct R { const char *line, *towards, *plat; int cd; uint8_t kind; };
  static const R rows[7] = {
      {"43", "Neuwaldegg", "1", 1, DEP_TRAM},
      {"U6", "Siebenhirten", "2", 2, DEP_METRO},
      {"13A", "Hauptbahnhof S U", "3", 4, DEP_BUS},
      {"D", "Absberggasse", "2", 6, DEP_TRAM},
      {"S80", "Hirschstetten", "1", 9, DEP_RAIL},
      {"U3", "Simmering", "1", 12, DEP_METRO},
      {"48A", "Volkstheater", "2", 15, DEP_BUS},
  };
  d.rowCount = 7;
  for (int i = 0; i < 7; i++) {
    Departure &r = d.rows[i];
    memset(&r, 0, sizeof(r));
    strlcpy(r.line, rows[i].line, sizeof(r.line));
    strlcpy(r.towards, rows[i].towards, sizeof(r.towards));
    strlcpy(r.platform, rows[i].plat, sizeof(r.platform));
    r.countdown = (int16_t)rows[i].cd;
    r.kind = rows[i].kind;
  }
}

static void handleTouch(bool &tapped, bool &swiped, int &dir) {
  int16_t x, y, z;
  bool down = touchPoll(x, y, z);
  if (down) {
    if (!g_touchDown) {
      g_touchDown = true;
      g_tStartMs = millis();
      g_tStartX = g_tLastX = x;
      g_tStartY = g_tLastY = y;
    }
    g_tLastX = x;
    g_tLastY = y;
  } else if (g_touchDown) {
    g_touchDown = false;
    int dx = g_tLastX - g_tStartX;
    int dy = g_tLastY - g_tStartY;
    uint32_t dt = millis() - g_tStartMs;
    Serial.printf("touch: x=%d y=%d dx=%d dy=%d dt=%lums\n", g_tStartX, g_tStartY, dx, dy, (unsigned long)dt);
    if (abs(dx) >= 30 && abs(dx) > abs(dy)) {
      swiped = true;
      dir = dx > 0 ? -1 : 1;
    } else if (dt < 1500 && abs(dx) < 30 && abs(dy) < 30) {
      tapped = true;
    }
  }
}

void uiSetBacklight(uint8_t percent) {
  uint32_t duty = (uint32_t)constrain((int)percent, 0, 100) * 255 / 100;
  ledcWrite(TFT_BL_PIN, duty);
}

void uiBegin() {
  tft.init();
  tft.setSwapBytes(false);
  Settings s;
  stateSettingsGet(s);
  g_rotation = 1;
  tft.setRotation(g_rotation);
  g_invert = s.invert;
  tft.invertDisplay(g_invert);
  g_bgr = s.bgr;
  applyPanelMode();
  ledcAttach(TFT_BL_PIN, 5000, 8);
  g_backlight = s.brightness;
  uiSetBacklight(g_backlight);
  touchBegin();
  g_state = UI_SPLASH;
  g_stateStart = millis();
  g_forceRedraw = true;
  drawSplash();
}

void uiInvalidate() {
  g_forceRedraw = true;
}

void uiSetDemo(bool on) {
  g_demo = on;
  g_testPattern = false;
  if (on) {
    g_state = UI_MAIN;
    g_forceRedraw = true;
  } else {
    g_forceRedraw = true;
  }
}

void uiService() {
  uint32_t now = millis();
  Settings s;
  stateSettingsGet(s);
  NetStatus net;
  stateNetGet(net);
  uint32_t seqS = stateSettingsSeq();

  if (s.brightness != g_backlight) {
    g_backlight = s.brightness;
    uiSetBacklight(g_backlight);
  }
  if (s.invert != g_invert) {
    g_invert = s.invert;
    tft.invertDisplay(g_invert);
    g_forceRedraw = true;
  }
  if (s.bgr != g_bgr) {
    g_bgr = s.bgr;
    applyPanelMode();
    g_forceRedraw = true;
  }

  if (g_testPattern) {
    bool tapped = false, swiped = false;
    int dir = 0;
    if (now - g_lastTouchPoll >= 25) {
      g_lastTouchPoll = now;
      handleTouch(tapped, swiped, dir);
    }
    if (tapped || swiped || millis() - g_testPatternMs > 60000) {
      g_testPattern = false;
      g_forceRedraw = true;
    }
    return;
  }

  if (seqS != g_seenSettingsSeq) {
    g_seenSettingsSeq = seqS;
    g_forceRedraw = true;
  }

  if (g_demo) {
    bool tapped = false, swiped = false;
    int dir = 0;
    if (now - g_lastTouchPoll >= 25) {
      g_lastTouchPoll = now;
      handleTouch(tapped, swiped, dir);
    }
    if (g_forceRedraw) {
      g_forceRedraw = false;
      TransitData d;
      makeDemoData(d);
      drawBoard(s, d);
    } else {
      char clk[8];
      computeClock(clk, sizeof(clk));
      if (strcmp(clk, g_clockShown) != 0) {
        drawClockRegion(clk);
        strlcpy(g_clockShown, clk, sizeof(g_clockShown));
      }
    }
    return;
  }

  // ---- state transitions driven by the network status ----
  UiState desired = g_state;
  switch (g_state) {
    case UI_SPLASH:
      if (now - g_stateStart > 1200) {
        if (net.state == NET_AP) desired = UI_SETUP;
        else if (net.state == NET_CONNECTING) desired = UI_CONNECTING;
        else if (net.state == NET_ONLINE) {
          desired = g_onlineInfoShown ? UI_MAIN : UI_ONLINE_INFO;
          if (desired == UI_ONLINE_INFO) { g_onlineInfoShown = true; g_onlineInfoUntil = now + 20000; }
        }
      }
      break;
    case UI_SETUP:
      if (net.state == NET_CONNECTING) desired = UI_CONNECTING;
      else if (net.state == NET_ONLINE) {
        desired = g_onlineInfoShown ? UI_MAIN : UI_ONLINE_INFO;
        if (desired == UI_ONLINE_INFO) { g_onlineInfoShown = true; g_onlineInfoUntil = now + 20000; }
      }
      break;
    case UI_CONNECTING:
      if (net.state == NET_AP) desired = UI_SETUP;
      else if (net.state == NET_ONLINE) {
        desired = g_onlineInfoShown ? UI_MAIN : UI_ONLINE_INFO;
        if (desired == UI_ONLINE_INFO) { g_onlineInfoShown = true; g_onlineInfoUntil = now + 20000; }
      }
      break;
    case UI_ONLINE_INFO:
      if (net.state == NET_AP) desired = UI_SETUP;
      else if (net.state == NET_CONNECTING) desired = UI_CONNECTING;
      else if (net.state == NET_ONLINE && now >= g_onlineInfoUntil) desired = UI_MAIN;
      break;
    case UI_MAIN:
      if (net.state == NET_AP) desired = UI_SETUP;
      else if (net.state == NET_CONNECTING) desired = UI_CONNECTING;
      break;
  }
  if (desired != g_state) {
    g_state = desired;
    g_stateStart = now;
    g_forceRedraw = true;
  }

  // ---- touch ----
  bool tapped = false, swiped = false;
  int dir = 0;
  if (now - g_lastTouchPoll >= 25) {
    g_lastTouchPoll = now;
    handleTouch(tapped, swiped, dir);
  }

  switch (g_state) {
    case UI_SPLASH:
      if (g_forceRedraw) {
        g_forceRedraw = false;
        drawSplash();
      }
      break;
    case UI_SETUP: {
      if (now - g_lastSetupCheck > 500) {
        g_lastSetupCheck = now;
        if (strcmp(g_lastSetupMsg, net.message) != 0 || strcmp(g_lastSetupSsid, net.apSsid) != 0) {
          strlcpy(g_lastSetupMsg, net.message, sizeof(g_lastSetupMsg));
          strlcpy(g_lastSetupSsid, net.apSsid, sizeof(g_lastSetupSsid));
          g_forceRedraw = true;
        }
      }
      if (g_forceRedraw) {
        g_forceRedraw = false;
        drawSetupScreen(net);
      }
      break;
    }
    case UI_CONNECTING:
      if (g_forceRedraw) {
        g_forceRedraw = false;
        g_lastSetupMsg[0] = 0;
        g_lastSetupSsid[0] = 0;
        drawConnectingScreen(s);
        g_lastPulse = now;
      }
      if (now - g_lastPulse >= 30) {
        g_lastPulse = now;
        drawPulseBar();
      }
      break;
    case UI_ONLINE_INFO:
      if (g_forceRedraw) {
        g_forceRedraw = false;
        drawOnlineInfo(net);
      }
      if (tapped) {
        g_state = UI_MAIN;
        g_stateStart = now;
        g_forceRedraw = true;
      }
      break;
    case UI_MAIN: {
      uint32_t dseq = stateTransitSeq();
      if (dseq != g_seenDataSeq) {
        g_seenDataSeq = dseq;
        g_forceRedraw = true;
      }
      if (tapped) {
        transitForce(0xFF);
      }
      if (g_forceRedraw) {
        g_forceRedraw = false;
        TransitData d;
        stateTransitGet(d);
        drawBoard(s, d);
        g_lastPulse = now;
      } else {
        char clk[8];
        computeClock(clk, sizeof(clk));
        if (strcmp(clk, g_clockShown) != 0) {
          drawClockRegion(clk);
          strlcpy(g_clockShown, clk, sizeof(g_clockShown));
        }
      }
      if (g_pulseOn && now - g_lastPulse >= 30) {
        g_lastPulse = now;
        drawPulseBar();
      }
      break;
    }
  }
}

// ---------------------------------------------------------------------------
// Debug screenshot: 24-bit BMP (320x240, bottom-up) streamed to any Print
// ---------------------------------------------------------------------------
void uiCaptureBmp(Print &out) {
  uint8_t hdr[54];
  memset(hdr, 0, sizeof(hdr));
  uint32_t imgSize = (uint32_t)LCD_W * LCD_H * 3;
  uint32_t fileSize = 54 + imgSize;
  hdr[0] = 'B'; hdr[1] = 'M';
  hdr[2] = fileSize & 0xFF; hdr[3] = (fileSize >> 8) & 0xFF; hdr[4] = (fileSize >> 16) & 0xFF; hdr[5] = (fileSize >> 24) & 0xFF;
  hdr[10] = 54;
  hdr[14] = 40;
  hdr[18] = LCD_W & 0xFF; hdr[19] = (LCD_W >> 8) & 0xFF;
  hdr[22] = LCD_H & 0xFF; hdr[23] = (LCD_H >> 8) & 0xFF;
  hdr[26] = 1;
  hdr[28] = 24;
  hdr[34] = imgSize & 0xFF; hdr[35] = (imgSize >> 8) & 0xFF; hdr[36] = (imgSize >> 16) & 0xFF; hdr[37] = (imgSize >> 24) & 0xFF;
  hdr[38] = 0x13; hdr[39] = 0x0B;
  hdr[42] = 0x13; hdr[43] = 0x0B;
  out.write(hdr, 54);

  const int CHUNK = 8;
  static uint16_t buf[LCD_W * CHUNK];
  static uint8_t line[LCD_W * 3];
  for (int y = LCD_H - CHUNK; y >= 0; y -= CHUNK) {
    tft.readRect(0, y, LCD_W, CHUNK, buf);
    for (int r = CHUNK - 1; r >= 0; r--) {
      uint16_t *row = buf + r * LCD_W;
      for (int x = 0; x < LCD_W; x++) {
        uint16_t v = row[x];
        uint16_t c = v;
        line[x * 3 + 0] = (uint8_t)((c & 0x1F) << 3);
        line[x * 3 + 1] = (uint8_t)(((c >> 5) & 0x3F) << 2);
        line[x * 3 + 2] = (uint8_t)(((c >> 11) & 0x1F) << 3);
      }
      out.write(line, LCD_W * 3);
    }
  }
  out.flush();
}
