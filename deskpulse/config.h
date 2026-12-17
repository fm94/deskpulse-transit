// DeskPulse Transit — product, pin and default configuration.
#pragma once

#define DP_NAME "DeskPulse"
#define DP_VERSION "2.0.0"
#define DP_BUILD __DATE__ " " __TIME__
#define DP_HOSTNAME_DEFAULT "deskpulse"

// ---- CYD touch pins (XPT2046 on its own SPI bus) ---------------------------
#define TOUCH_SCLK 25
#define TOUCH_MISO 39
#define TOUCH_MOSI 32
#define TOUCH_CS 33
#define TOUCH_IRQ 36

// Touch raw -> pixel mapping (typical CYD values, see touch.cpp)
#define TOUCH_RAW_X_MIN 200
#define TOUCH_RAW_X_MAX 3700
#define TOUCH_RAW_Y_MIN 240
#define TOUCH_RAW_Y_MAX 3800

// ---- display ---------------------------------------------------------------
#define LCD_W 320
#define LCD_H 240
#define TFT_BL_PIN 21

// ---- defaults --------------------------------------------------------------
#define DEF_TZ "CET-1CEST,M3.5.0,M10.5.0/3"   // Europe/Vienna
#define DEF_LAT 48.2082f                        // central Vienna until you set your own stop
#define DEF_LON 16.3738f
#define DEF_RADIUS_M 400
#define DEF_BRIGHTNESS 85
#define MIN_RADIUS_M 100
#define MAX_RADIUS_M 800

// ---- polling / limits ------------------------------------------------------
#define MAX_DEP 7                    // departure rows on the display
#define MAX_RBL 16                   // cached nearby Wiener Linien stops
#define WL_POLL_MS 60000UL           // Wiener Linien monitor poll (1 request/cycle)
#define RAIL_POLL_MS 120000UL        // OEBB station board poll
#define STOPS_TTL_SEC (12UL * 3600UL)  // re-read the stop directory every 12 h
#define WL_MIN_BACKOFF_MS 120000UL   // wait after "Abfragelimit erreicht"
#define WL_MAX_BACKOFF_MS 600000UL
#define RAIL_RADIUS_SLACK 150        // metres: OEBB stations can be big

// ---- network ---------------------------------------------------------------
#define AP_SSID_PREFIX "DeskPulse-Setup"
#define NTP_SERVER1 "pool.ntp.org"
#define NTP_SERVER2 "time.cloudflare.com"
#define NTP_SERVER3 "time.google.com"
#define USER_AGENT "DeskPulse/" DP_VERSION

// ---- data sources ----------------------------------------------------------
#define WL_MONITOR_URL "https://www.wienerlinien.at/ogd_realtime/monitor?rbl="
#define WL_STOPS_URL "https://www.wienerlinien.at/ogd_realtime/doku/ogd/wienerlinien-ogd-haltepunkte.csv"
#define OEBB_MGATE_URL "https://fahrplan.oebb.at/bin/mgate.exe"
#define OEBB_AID "OWDL4fE4ixNiPBBm"
