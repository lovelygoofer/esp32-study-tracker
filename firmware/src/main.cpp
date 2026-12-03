// ESP32 RFID Desk Study Tracker
// RC522 (SPI) + DS3231 & SSD1306 (shared I2C) + 1 button + optional buzzer.
#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <LittleFS.h>
#include <MFRC522.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <RTClib.h>
#include <ArduinoJson.h>
#include <time.h>
#include "config.h"

// ----------------------------------------------------------------- pins
// RC522 on the VSPI bus
constexpr uint8_t PIN_SCK  = 18;
constexpr uint8_t PIN_MISO = 19;
constexpr uint8_t PIN_MOSI = 23;
constexpr uint8_t PIN_SS   = 5;   // RC522 "SDA" pin
constexpr uint8_t PIN_RST  = 27;
// I2C bus shared by OLED (0x3C) and DS3231 (0x68)
constexpr uint8_t PIN_SDA  = 21;
constexpr uint8_t PIN_SCL  = 22;
// Break button: GPIO32 -> button -> GND (internal pull-up)
constexpr uint8_t PIN_BUTTON = 32;

// ------------------------------------------------------------- hardware
MFRC522 rfid(PIN_SS, PIN_RST);
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
#ifdef USE_DS1307
RTC_DS1307 rtc;
#else
RTC_DS3231 rtc;
#endif
Preferences prefs;

// ---------------------------------------------------------------- state
enum class Mode : uint8_t { IDLE = 0, STUDYING = 1, BREAK = 2 };

// Persisted to NVS on every transition so a reboot / power cut resumes the session.
struct Session {
  Mode     mode = Mode::IDLE;
  char     tagUid[21] = "";
  char     tagName[17] = "";
  char     sessionId[17] = "";
  uint32_t sessionStart = 0;  // unix UTC
  uint32_t segmentStart = 0;  // start of the current study or break segment
  uint32_t studyAccum = 0;    // finished study seconds (excludes current segment)
  uint32_t breakAccum = 0;
  bool     timeOk = false;    // was the clock valid when the session started?
};
Session S;

const char* QUEUE_FILE = "/queue.jsonl";
int  queueCount = 0;
bool lastSyncOk = false;
uint32_t nextSyncAt = 0;
uint32_t syncBackoff = 5000;

bool rtcOk = false;
bool timeValid = false;
uint32_t baseUnix = 0, baseMillis = 0;

bool screenOn = true, screenDim = false;
uint32_t lastActivity = 0;
char flash1[22] = "", flash2[22] = "";
uint32_t flashUntil = 0;

// ---------------------------------------------------------------- clock
uint32_t nowUnix() { return baseUnix + (millis() - baseMillis) / 1000; }
void setClock(uint32_t unix) { baseUnix = unix; baseMillis = millis(); }
uint32_t secsBetween(uint32_t a, uint32_t b) { return b > a ? b - a : 0; }
DateTime localNow() { return DateTime(nowUnix() + TZ_OFFSET_SECONDS); }

void saveSession() { prefs.putBytes("sess", &S, sizeof(S)); }

// Called when NTP gives us real time.
void applyTrueTime(uint32_t t) {
  int64_t delta = (int64_t)t - (int64_t)nowUnix();
  // If the clock was garbage when a session started, shift the session so
  // elapsed time stays correct.
  if (S.mode != Mode::IDLE && !S.timeOk) {
    S.sessionStart += delta;
    S.segmentStart += delta;
    S.timeOk = true;
    saveSession();
  }
  setClock(t);
  if (rtcOk) rtc.adjust(DateTime(t));
  timeValid = true;
  Serial.printf("[time] NTP sync, corrected by %lld s\n", (long long)delta);
}

void handleTime() {
  // NTP (when online)
  static bool sntpStarted = false, applied = false;
  static uint32_t lastApplied = 0;
  if (WiFi.status() == WL_CONNECTED) {
    if (!sntpStarted) { configTime(0, 0, NTP_SERVER); sntpStarted = true; }
    time_t t = time(nullptr);
    if (t > 1700000000 && (!applied || millis() - lastApplied > 6UL * 3600UL * 1000UL)) {
      applyTrueTime((uint32_t)t);
      applied = true;
      lastApplied = millis();
    }
  }
  // Re-anchor to the RTC every 10 min (millis() drifts more than the DS3231)
  static uint32_t lastRtc = 0;
  if (rtcOk && timeValid && millis() - lastRtc > 10UL * 60UL * 1000UL) {
    lastRtc = millis();
    setClock(rtc.now().unixtime());
  }
}

// ---------------------------------------------------------------- today total
uint32_t todaySaved() {
  if (!timeValid) return 0;
  uint32_t day = (nowUnix() + TZ_OFFSET_SECONDS) / 86400;
  return prefs.getUInt("tday", 0) == day ? prefs.getUInt("tsec", 0) : 0;
}
void addToday(uint32_t secs, uint32_t endAt) {
  if (!timeValid) return;
  uint32_t day = (endAt + TZ_OFFSET_SECONDS) / 86400;
  uint32_t cur = prefs.getUInt("tday", 0) == day ? prefs.getUInt("tsec", 0) : 0;
  prefs.putUInt("tday", day);
  prefs.putUInt("tsec", cur + secs);
}

// ---------------------------------------------------------------- feedback
void beep(int n) {
  if (PIN_BUZZER < 0) return;
  for (int i = 0; i < n; i++) {
    digitalWrite(PIN_BUZZER, HIGH); delay(60);
    digitalWrite(PIN_BUZZER, LOW);  if (i < n - 1) delay(80);
  }
}

void wakeScreen() {
  lastActivity = millis();
  if (!screenOn) { oled.ssd1306_command(SSD1306_DISPLAYON); screenOn = true; }
  if (screenDim) { oled.dim(false); screenDim = false; }
}

void flash(const char* a, const char* b = "", uint32_t ms = 1800) {
  strlcpy(flash1, a, sizeof(flash1));
  strlcpy(flash2, b, sizeof(flash2));
  flashUntil = millis() + ms;
  wakeScreen();
}

void fmtHMS(char* out, size_t n, uint32_t s) {
  snprintf(out, n, "%02lu:%02lu:%02lu", (unsigned long)(s / 3600),
           (unsigned long)(s / 60 % 60), (unsigned long)(s % 60));
}
void fmtHM(char* out, size_t n, uint32_t s) {
  snprintf(out, n, "%luh%02lum", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60));
}

// ---------------------------------------------------------------- queue
void randomId(char* out) {  // 16 hex chars
  snprintf(out, 17, "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
}

int countQueue() {
  File f = LittleFS.open(QUEUE_FILE, "r");
  if (!f) return 0;
  int n = 0;
  while (f.available()) { String l = f.readStringUntil('\n'); l.trim(); if (l.length()) n++; }
  f.close();
  return n;
}

void enqueueEvent(const char* type, uint32_t ts, int32_t study = -1, int32_t brk = -1,
                  bool autoStopped = false) {
  JsonDocument doc;
  char id[17]; randomId(id);
  doc["event_id"]   = id;  // unique; server de-duplicates on this
  doc["device_id"]  = DEVICE_ID;
  doc["event_type"] = type;
  doc["session_id"] = S.sessionId;
  doc["tag_uid"]    = S.tagUid;
  doc["tag_name"]   = S.tagName;
  doc["timestamp"]  = ts;  // unix UTC
  doc["time_valid"] = timeValid;
  if (study >= 0) doc["duration_seconds"] = study;
  if (brk >= 0)   doc["break_seconds"] = brk;
  if (autoStopped) doc["auto_stopped"] = true;

  File f = LittleFS.open(QUEUE_FILE, "a");
  if (!f) { Serial.println("[queue] open failed"); return; }
  serializeJson(doc, f);
  f.print('\n');
  f.close();
  queueCount++;
  nextSyncAt = millis();  // try to send right away
  Serial.printf("[queue] +%s (%d pending)\n", type, queueCount);
}

// Sends up to 20 queued events as one JSON array. Returns true if the queue shrank.
bool syncOnce() {
  if (queueCount == 0 || WiFi.status() != WL_CONNECTED) return false;
  File f = LittleFS.open(QUEUE_FILE, "r");
  if (!f) { queueCount = 0; return false; }
  String body = "[";
  int n = 0;
  while (f.available() && n < 20) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (!line.length()) continue;
    if (n) body += ',';
    body += line;
    n++;
  }
  String rest = f.readString();
  f.close();
  body += "]";
  if (n == 0) { LittleFS.remove(QUEUE_FILE); queueCount = 0; return false; }

  HTTPClient http;
  http.setConnectTimeout(1500);
  http.setTimeout(3000);
  http.begin(SERVER_URL);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("X-Auth-Token", AUTH_TOKEN);
  int code = http.POST(body);
  http.end();

  if (code >= 200 && code < 300) {
    File w = LittleFS.open(QUEUE_FILE, "w");
    w.print(rest);
    w.close();
    queueCount = countQueue();
    lastSyncOk = true;
    syncBackoff = 5000;
    Serial.printf("[sync] sent %d, %d left\n", n, queueCount);
    return true;
  }
  lastSyncOk = false;
  syncBackoff = (syncBackoff * 2 > 120000UL) ? 120000UL : syncBackoff * 2;
  Serial.printf("[sync] failed (HTTP %d), retry in %lus\n", code, (unsigned long)(syncBackoff / 1000));
  return false;
}

void handleSync() {
  if ((int32_t)(millis() - nextSyncAt) < 0) return;
  if (syncOnce()) nextSyncAt = millis() + (queueCount ? 200 : 0);
  else nextSyncAt = millis() + syncBackoff;
}

// ---------------------------------------------------------------- state machine
uint32_t studyNow() {
  return S.studyAccum + (S.mode == Mode::STUDYING ? secsBetween(S.segmentStart, nowUnix()) : 0);
}

void startSession(const char* uid, const char* name) {
  uint32_t now = nowUnix();
  S = Session();
  S.mode = Mode::STUDYING;
  strlcpy(S.tagUid, uid, sizeof(S.tagUid));
  strlcpy(S.tagName, name, sizeof(S.tagName));
  randomId(S.sessionId);
  S.sessionStart = S.segmentStart = now;
  S.timeOk = timeValid;
  saveSession();
  enqueueEvent("session_start", now);
  flash("Clocked In", name);
  beep(1);
}

void startBreak() {
  uint32_t now = nowUnix();
  S.studyAccum += secsBetween(S.segmentStart, now);
  S.segmentStart = now;
  S.mode = Mode::BREAK;
  saveSession();
  enqueueEvent("break_start", now);
  flash("Break", "press again to resume");
  beep(1);
}

void endBreak() {
  uint32_t now = nowUnix();
  S.breakAccum += secsBetween(S.segmentStart, now);
  S.segmentStart = now;
  S.mode = Mode::STUDYING;
  saveSession();
  enqueueEvent("break_end", now);
  flash("Back to it");
  beep(1);
}

void drawNow();

void endSession(bool autoStopped, uint32_t endAt) {
  if (S.mode == Mode::STUDYING) S.studyAccum += secsBetween(S.segmentStart, endAt);
  else if (S.mode == Mode::BREAK) S.breakAccum += secsBetween(S.segmentStart, endAt);
  uint32_t study = S.studyAccum;
  enqueueEvent("session_end", endAt, study, S.breakAccum, autoStopped);
  addToday(study, endAt);
  S = Session();
  saveSession();

  char dur[22];
  fmtHMS(dur, sizeof(dur), study);
  flash("Saving...", dur, 5000);
  drawNow();
  syncOnce();  // try immediately so the confirmation is honest
  flash(autoStopped ? "Auto-stopped" : (queueCount == 0 ? "Saved!" : "Offline - Queued"), dur, 2500);
  beep(autoStopped ? 3 : 2);
}

void checkAutoStop() {
  if (S.mode == Mode::STUDYING && studyNow() >= MAX_STUDY_SECONDS) {
    endSession(true, S.segmentStart + (MAX_STUDY_SECONDS - S.studyAccum));
  } else if (S.mode == Mode::BREAK && secsBetween(S.segmentStart, nowUnix()) >= MAX_BREAK_SECONDS) {
    endSession(true, S.segmentStart);  // abandoned break: end the session when the break began
  }
}

// ---------------------------------------------------------------- inputs
const TagDef* findTag(const String& uid) {
  for (const auto& t : KNOWN_TAGS)
    if (uid.equalsIgnoreCase(t.uid)) return &t;
  return nullptr;
}

void onTag(const String& uid) {
  wakeScreen();
  Serial.printf("[rfid] tag %s\n", uid.c_str());
  // Registered tags use their name from KNOWN_TAGS; any other tag is labelled "study".
  static const TagDef anyTag = {"", "study"};
  const TagDef* t = findTag(uid);
  if (!t) t = &anyTag;

  if (S.mode == Mode::IDLE) {
    startSession(uid.c_str(), t->name);  // 1st swipe: start
  } else {
    endSession(false, nowUnix());        // 2nd swipe: end
  }
}

void onButton() {
  bool wasOff = !screenOn;
  wakeScreen();
  if (S.mode == Mode::STUDYING) startBreak();
  else if (S.mode == Mode::BREAK) endBreak();
  else if (!wasOff) flash("Tap a tag", "to start studying");
}

String readTag() {
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) return "";
  String uid;
  for (byte i = 0; i < rfid.uid.size; i++) {
    char b[3];
    snprintf(b, sizeof(b), "%02X", rfid.uid.uidByte[i]);
    uid += b;
  }
  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  return uid;
}

void handleRfid() {
  static uint32_t lastPoll = 0, lastTagMs = 0, lastHealth = 0;
  static String lastUid;
  if (millis() - lastPoll < 80) return;
  lastPoll = millis();

  String uid = readTag();
  if (uid.length()) {
    bool repeat = (uid == lastUid && millis() - lastTagMs < 2500);
    lastUid = uid;
    lastTagMs = millis();
    if (!repeat) onTag(uid);
  }
  // RC522 modules occasionally lock up; re-init if the chip stops answering.
  if (millis() - lastHealth > 30000) {
    lastHealth = millis();
    byte v = rfid.PCD_ReadRegister(MFRC522::VersionReg);
    if (v == 0x00 || v == 0xFF) { Serial.println("[rfid] reinit"); rfid.PCD_Init(); }
  }
}

void handleButton() {
  static bool lastRead = HIGH, stable = HIGH;
  static uint32_t changedAt = 0;
  bool r = digitalRead(PIN_BUTTON);
  if (r != lastRead) { lastRead = r; changedAt = millis(); }
  if (millis() - changedAt > 30 && r != stable) {
    stable = r;
    if (stable == LOW) onButton();
  }
}

void handleWifi() {
  static uint32_t downSince = 0;
  if (WiFi.status() == WL_CONNECTED) { downSince = 0; return; }
  if (!downSince) downSince = millis();
  if (millis() - downSince > 30000) { WiFi.reconnect(); downSince = millis(); }
}

// ---------------------------------------------------------------- display
void drawStatusBar() {
  // Wi-Fi bars (top right), or an X when offline
  int x = 118;
  if (WiFi.status() == WL_CONNECTED) {
    for (int i = 0; i < 3; i++) oled.fillRect(x + i * 3, 6 - (i + 1) * 2, 2, (i + 1) * 2, SSD1306_WHITE);
  } else {
    oled.drawLine(x, 0, x + 7, 6, SSD1306_WHITE);
    oled.drawLine(x, 6, x + 7, 0, SSD1306_WHITE);
  }
  if (queueCount) {
    oled.setTextSize(1);
    oled.setCursor(92, 0);
    oled.printf("Q%d", queueCount);
  }
}

void centerText(const char* s, int y, int size) {
  oled.setTextSize(size);
  int w = strlen(s) * 6 * size;
  oled.setCursor((128 - w) / 2, y);
  oled.print(s);
}

void drawNow() {
  if (!screenOn) return;
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  char buf[24];

  if ((int32_t)(millis() - flashUntil) < 0) {
    centerText(flash1, 14, strlen(flash1) <= 10 ? 2 : 1);
    centerText(flash2, 44, 1);
    oled.display();
    return;
  }

  // Shift everything by up to 1 px every minute to spread OLED wear.
  uint32_t m = nowUnix() / 60;
  int ox = (int)(m % 3) - 1, oy = (int)((m / 3) % 3) - 1;

  drawStatusBar();
  oled.setTextSize(1);
  if (S.mode == Mode::IDLE) {
    DateTime t = localNow();
    if (timeValid) {
      snprintf(buf, sizeof(buf), "%02d:%02d", t.hour(), t.minute());
      centerText(buf, 16 + oy, 3);
      static const char* days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
      static const char* mons[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
      snprintf(buf, sizeof(buf), "%s %02d %s %d", days[t.dayOfTheWeek()], t.day(),
               mons[t.month() - 1], t.year());
      centerText(buf, 42 + oy, 1);
    } else {
      centerText("--:--", 16, 3);
      centerText("time not set (Wi-Fi)", 42, 1);
    }
    char hm[12];
    fmtHM(hm, sizeof(hm), todaySaved());
    snprintf(buf, sizeof(buf), "Today %s", hm);
    centerText(buf, 56 + oy, 1);
  } else {
    bool studying = S.mode == Mode::STUDYING;
    oled.setCursor(0 + ox + 1, 0);
    oled.print(studying ? "STUDYING" : "BREAK");
    oled.setCursor(0 + ox + 1, 10);
    oled.print(S.tagName);
    uint32_t big = studying ? studyNow() : secsBetween(S.segmentStart, nowUnix());
    fmtHMS(buf, sizeof(buf), big);
    centerText(buf, 26 + oy, 2);
    char hm[12];
    if (studying) {
      fmtHM(hm, sizeof(hm), todaySaved() + studyNow());
      snprintf(buf, sizeof(buf), "Today %s", hm);
    } else {
      fmtHM(hm, sizeof(hm), studyNow());
      snprintf(buf, sizeof(buf), "Studied %s", hm);
    }
    centerText(buf, 54 + oy, 1);
  }
  oled.display();
}

void handleDisplay() {
  static uint32_t lastDraw = 0;
  bool idleTooLong = millis() - lastActivity > SCREEN_TIMEOUT_MS;
  if (idleTooLong && (int32_t)(millis() - flashUntil) >= 0) {
    if (S.mode == Mode::IDLE && screenOn) {
      oled.ssd1306_command(SSD1306_DISPLAYOFF);
      screenOn = false;
    } else if (S.mode != Mode::IDLE && !screenDim) {
      oled.dim(true);
      screenDim = true;
    }
  }
  if (millis() - lastDraw >= 250) { lastDraw = millis(); drawNow(); }
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  Serial.begin(115200);
  delay(200);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  if (PIN_BUZZER >= 0) { pinMode(PIN_BUZZER, OUTPUT); digitalWrite(PIN_BUZZER, LOW); }

  Wire.begin(PIN_SDA, PIN_SCL);
  if (!oled.begin(SSD1306_SWITCHCAPVCC, 0x3C)) Serial.println("[oled] not found at 0x3C");
  oled.clearDisplay();
  oled.display();

  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, PIN_SS);
  rfid.PCD_Init();
  Serial.printf("[rfid] version 0x%02X\n", rfid.PCD_ReadRegister(MFRC522::VersionReg));

  rtcOk = rtc.begin();
  if (rtcOk) {
    DateTime t = rtc.now();
#ifdef USE_DS1307
    bool lost = !rtc.isrunning();
#else
    bool lost = rtc.lostPower();
#endif
    timeValid = !lost && t.year() >= 2025;
    setClock(t.unixtime());
  } else {
    Serial.println("[rtc] RTC not found");
  }

  if (!LittleFS.begin(true)) Serial.println("[fs] LittleFS mount failed");
  queueCount = countQueue();

  prefs.begin("tracker", false);
  if (prefs.getBytesLength("sess") == sizeof(S)) prefs.getBytes("sess", &S, sizeof(S));
  if (S.mode != Mode::IDLE) flash("Resumed", S.tagName);

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);

  lastActivity = millis();
  Serial.printf("[boot] time %s, %d queued, mode %d\n", timeValid ? "ok" : "NOT SET", queueCount,
                (int)S.mode);
}

void loop() {
  handleButton();
  handleRfid();
  handleWifi();
  handleTime();
  checkAutoStop();
  handleSync();
  handleDisplay();
  delay(5);
}
