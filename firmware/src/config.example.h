#pragma once
// =====================================================================
//  Copy this file to config.h (same folder) and edit it. config.h is git-ignored.
// =====================================================================

// ---- Wi-Fi (2.4 GHz only; the ESP32 can't see 5 GHz networks) ----
#define WIFI_SSID     "your-wifi-name"
#define WIFI_PASS     "your-wifi-password"

// ---- Companion server on your computer ----
// Give your computer a fixed IP (DHCP reservation in the router) and put it here.
#define SERVER_URL    "http://192.168.1.50:5005/events"
#define AUTH_TOKEN    "change-me-to-something-random"   // must match the server's --token
#define DEVICE_ID     "desk-01"

// ---- Time ----
// The RTC stores UTC. This offset is only used for the on-screen clock and
// the "today" total. Vietnam = UTC+7, no DST.
#define TZ_OFFSET_SECONDS (7L * 3600L)
#define NTP_SERVER        "pool.ntp.org"

// ---- Known tags ----
// Flash once, tap each tag, and copy the UID shown on the OLED / Serial Monitor here.
// The name is sent to the computer as the session's tag, so you can use it as a
// subject label (e.g. fob = "general", card = "sat-math").
struct TagDef { const char* uid; const char* name; };
static const TagDef KNOWN_TAGS[] = {
  {"A1B2C3D4", "fob"},
  {"11223344", "card"},
};

// ---- Safeguards ----
#define MAX_STUDY_SECONDS   (4UL * 3600UL)  // auto-stop if you forget to tap out
#define MAX_BREAK_SECONDS   (45UL * 60UL)   // a break this long ends the session
#define SCREEN_TIMEOUT_MS   (60UL * 1000UL) // idle: screen off; studying: dimmed

// ---- RTC model ----
// Default is DS3231. Uncomment the line below if your module is a DS1307.
// #define USE_DS1307

// ---- Optional active buzzer (set to -1 if you have none) ----
#define PIN_BUZZER 25
