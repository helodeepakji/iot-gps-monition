#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <TinyGPSPlus.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>

// ------------------------- Settings you can change -------------------------
#define GPS_RX 6          // ESP32-C3 RX  <- GPS TX
#define GPS_TX 5          // ESP32-C3 TX  -> GPS RX
#define GPS_BAUD 9600
#define LED_PIN 8         // Onboard blue LED (active LOW)

#define TFT_SCL 0
#define TFT_SDA 1
#define TFT_DC 2
#define TFT_CS 3
#define TFT_RST 4
#define TFT_WIDTH 240
#define TFT_HEIGHT 240

const char* AP_SSID  = "Bike-GPS-Tracker";
const char* AP_PASS  = "12345678";   // at least 8 characters, change it
const char* HOSTNAME = "bikegps";    // -> http://bikegps.local

const int MAX_SAVED = 3;
const unsigned long ATTEMPT_TIMEOUT_MS  = 15000;  // time to try one network
const unsigned long RETRY_PAUSE_MS      = 8000;   // pause after trying all networks
const unsigned long RETRY_PAUSE_BUSY_MS = 40000;  // longer pause while a phone uses the setup network
// ---------------------------------------------------------------------------

TinyGPSPlus gps;
WebServer server(80);
Preferences prefs;
SPIClass displaySPI(FSPI);
Adafruit_ST7789 tft(&displaySPI, TFT_CS, TFT_DC, TFT_RST);
bool displayReady = false;

// Satellite SNR from $GPGSV sentences (4 satellites per sentence)
TinyGPSCustom totalSatsInView(gps, "GPGSV", 3);
TinyGPSCustom sat1Prn(gps, "GPGSV", 4);
TinyGPSCustom sat1Snr(gps, "GPGSV", 7);
TinyGPSCustom sat2Prn(gps, "GPGSV", 8);
TinyGPSCustom sat2Snr(gps, "GPGSV", 11);
TinyGPSCustom sat3Prn(gps, "GPGSV", 12);
TinyGPSCustom sat3Snr(gps, "GPGSV", 15);
TinyGPSCustom sat4Prn(gps, "GPGSV", 16);
TinyGPSCustom sat4Snr(gps, "GPGSV", 19);

int snrMap[33] = {0};
unsigned long snrSeen[33] = {0};

// ------------------------------ Saved Wi-Fi --------------------------------
struct SavedNet { String ssid; String pass; };
SavedNet saved[MAX_SAVED];
int savedCount = 0;
String lastIp;

bool staConnected = false;
bool attempting = false;
bool userAttempt = false;
bool userAttemptFailed = false;
int tryIndex = 0;
String attemptSsid;
unsigned long attemptStarted = 0;
unsigned long nextAttemptAt = 0;

void loadSaved() {
  prefs.begin("wifi", false);
  savedCount = constrain(prefs.getInt("n", 0), 0, MAX_SAVED);
  for (int i = 0; i < savedCount; i++) {
    saved[i].ssid = prefs.getString(("s" + String(i)).c_str(), "");
    saved[i].pass = prefs.getString(("p" + String(i)).c_str(), "");
  }
  lastIp = prefs.getString("ip", "");
  prefs.end();
}

void storeSaved() {
  prefs.begin("wifi", false);
  prefs.putInt("n", savedCount);
  for (int i = 0; i < MAX_SAVED; i++) {
    String s = "s" + String(i), p = "p" + String(i);
    if (i < savedCount) {
      prefs.putString(s.c_str(), saved[i].ssid);
      prefs.putString(p.c_str(), saved[i].pass);
    } else {
      if (prefs.isKey(s.c_str())) prefs.remove(s.c_str());
      if (prefs.isKey(p.c_str())) prefs.remove(p.c_str());
    }
  }
  prefs.end();
}

String credentialError(const String& ssid, const String& pass) {
  if (ssid.length() == 0 || ssid.length() > 32) return "Wi-Fi name must be 1-32 characters.";
  if (pass.length() > 0 && (pass.length() < 8 || pass.length() > 64)) return "Password must be 8-64 characters (or blank for an open network).";
  return "";
}

void startAttempt(int idx, bool byUser) {
  if (savedCount == 0) return;
  tryIndex = idx % savedCount;
  attemptSsid = saved[tryIndex].ssid;
  attempting = true;
  staConnected = false;
  userAttempt = byUser;
  if (byUser) userAttemptFailed = false;
  attemptStarted = millis();
  WiFi.disconnect(false);
  if (saved[tryIndex].pass.length()) WiFi.begin(attemptSsid.c_str(), saved[tryIndex].pass.c_str());
  else WiFi.begin(attemptSsid.c_str());
  Serial.printf("[WIFI] Trying \"%s\"\n", attemptSsid.c_str());
}

// Adds (or updates) a network, puts it first, and connects to it now.
void saveNetwork(const String& ssid, const String& pass) {
  int existing = -1;
  for (int i = 0; i < savedCount; i++) if (saved[i].ssid == ssid) existing = i;
  int last = (existing >= 0) ? existing : min(savedCount, MAX_SAVED - 1);
  for (int i = last; i > 0; i--) saved[i] = saved[i - 1];
  saved[0].ssid = ssid;
  saved[0].pass = pass;
  if (existing < 0 && savedCount < MAX_SAVED) savedCount++;
  storeSaved();
  startAttempt(0, true);
}

void forgetNetwork(const String& ssid) {
  int idx = -1;
  for (int i = 0; i < savedCount; i++) if (saved[i].ssid == ssid) idx = i;
  if (idx < 0) return;
  for (int i = idx; i < savedCount - 1; i++) saved[i] = saved[i + 1];
  savedCount--;
  storeSaved();
  if ((staConnected && WiFi.SSID() == ssid) || (attempting && attemptSsid == ssid)) {
    WiFi.disconnect(false);
    attempting = false;
    staConnected = false;
  }
  tryIndex = 0;
  nextAttemptAt = millis() + 1000;
}

void onConnected() {
  String ip = WiFi.localIP().toString();
  Serial.printf("[WIFI] Connected to \"%s\"\n", WiFi.SSID().c_str());
  Serial.println("[IP] http://" + ip + "/");
  if (ip != lastIp) {   // write flash only when the address changes
    lastIp = ip;
    prefs.begin("wifi", false);
    prefs.putString("ip", lastIp);
    prefs.end();
  }
}

void wifiTick() {
  unsigned long now = millis();
  bool up = WiFi.status() == WL_CONNECTED;
  if (up && attempting && WiFi.SSID() != attemptSsid) up = false;  // old link still closing

  if (up) {
    if (!staConnected) {
      staConnected = true;
      attempting = false;
      userAttemptFailed = false;
      onConnected();
    }
    return;
  }

  if (staConnected) {   // connection dropped: retry the same network right away
    staConnected = false;
    attempting = false;
    nextAttemptAt = now;
    Serial.println("[WIFI] Connection lost, reconnecting...");
  }
  if (savedCount == 0) return;
  if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) return;

  if (attempting) {
    if (now - attemptStarted < ATTEMPT_TIMEOUT_MS) return;
    attempting = false;
    WiFi.disconnect(false);
    Serial.printf("[WIFI] Could not join \"%s\"\n", attemptSsid.c_str());
    if (userAttempt) userAttemptFailed = true;
    tryIndex = (tryIndex + 1) % savedCount;
    unsigned long pause = 300;
    if (tryIndex == 0) pause = WiFi.softAPgetStationNum() > 0 ? RETRY_PAUSE_BUSY_MS : RETRY_PAUSE_MS;
    nextAttemptAt = now + pause;
    return;
  }

  if ((long)(now - nextAttemptAt) >= 0) startAttempt(tryIndex, false);
}

// ------------------------------- JSON helpers ------------------------------
void appendJsonString(String& json, const String& value) {
  const char* hex = "0123456789abcdef";
  json += '"';
  for (size_t i = 0; i < value.length(); i++) {
    uint8_t c = static_cast<uint8_t>(value.charAt(i));
    if (c == '"' || c == '\\') { json += '\\'; json += static_cast<char>(c); }
    else if (c < 0x20) { json += "\\u00"; json += hex[c >> 4]; json += hex[c & 0x0f]; }
    else json += static_cast<char>(c);
  }
  json += '"';
}

void sendJsonError(int code, const String& message) {
  String json = "{\"error\":";
  appendJsonString(json, message);
  json += "}";
  server.send(code, "application/json", json);
}

// ---------------------------------- GPS ------------------------------------
void recordSnr(const char* prnStr, const char* snrStr) {
  int prn = atoi(prnStr);
  if (prn >= 1 && prn <= 32) {
    snrMap[prn] = atoi(snrStr);
    snrSeen[prn] = millis();
  }
}

String getGpsJson() {
  bool valid = gps.location.isValid() && gps.location.age() < 5000;
  double speed = gps.speed.isValid() ? gps.speed.kmph() : 0.0;
  String json;
  json.reserve(400);
  json = "{\"valid\":";
  json += valid ? "true" : "false";
  json += ",\"lat\":" + String(valid ? gps.location.lat() : 0.0, 6);
  json += ",\"lng\":" + String(valid ? gps.location.lng() : 0.0, 6);
  json += ",\"speed\":" + String(speed, 1);
  json += ",\"speed_kmph\":" + String(speed, 1);
  json += ",\"course\":" + String(gps.course.isValid() ? gps.course.deg() : -1.0, 0);
  json += ",\"alt\":" + String(gps.altitude.isValid() ? gps.altitude.meters() : 0.0, 1);
  json += ",\"hdop\":" + String(gps.hdop.isValid() ? gps.hdop.hdop() : 0.0, 1);
  json += ",\"sats\":" + String(gps.satellites.isValid() ? gps.satellites.value() : 0);
  json += ",\"in_view\":" + String(atoi(totalSatsInView.value()));
  json += ",\"chars\":" + String(gps.charsProcessed());
  json += ",\"signals\":[";
  bool first = true;
  unsigned long now = millis();
  for (int i = 1; i <= 32; i++) {
    if (snrMap[i] > 0 && now - snrSeen[i] < 10000) {
      if (!first) json += ",";
      json += "{\"prn\":" + String(i) + ",\"snr\":" + String(snrMap[i]) + "}";
      first = false;
    }
  }
  json += "]}";
  return json;
}

// -------------------------------- Display -----------------------------------
void initDisplay() {
  displaySPI.begin(TFT_SCL, -1, TFT_SDA, TFT_CS);
  tft.init(TFT_WIDTH, TFT_HEIGHT);
  tft.setRotation(0);
  tft.fillScreen(ST77XX_BLACK);
  tft.setTextWrap(false);
  displayReady = true;

  tft.setTextColor(ST77XX_CYAN);
  tft.setTextSize(2);
  tft.setCursor(8, 8);
  tft.print("BIKE GPS");
  tft.drawLine(0, 34, TFT_WIDTH - 1, 34, 0x4208);
  tft.setTextColor(ST77XX_WHITE);
  tft.setTextSize(2);
  tft.setCursor(8, 44);
  tft.print("Starting...");
}

void updateDisplay() {
  if (!displayReady) return;

  bool valid = gps.location.isValid() && gps.location.age() < 5000;
  double speed = gps.speed.isValid() ? gps.speed.kmph() : 0.0;
  double altitude = gps.altitude.isValid() ? gps.altitude.meters() : 0.0;
  double hdop = gps.hdop.isValid() ? gps.hdop.hdop() : 0.0;
  int satellites = gps.satellites.isValid() ? gps.satellites.value() : 0;

  tft.fillScreen(ST77XX_BLACK);

  tft.setTextColor(valid ? ST77XX_GREEN : ST77XX_YELLOW);
  tft.setTextSize(2);
  tft.setCursor(8, 8);
  tft.print(valid ? "GPS FIX" : "SEARCHING");
  tft.setTextColor(ST77XX_WHITE);
  tft.setTextSize(1);
  tft.setCursor(170, 12);
  tft.print(valid ? "FIX" : "WAIT");

  tft.drawLine(0, 34, TFT_WIDTH - 1, 34, 0x4208);

  tft.setTextColor(ST77XX_CYAN);
  tft.setTextSize(1);
  tft.setCursor(8, 48);
  tft.print("SPEED");
  tft.setTextColor(ST77XX_WHITE);
  tft.setTextSize(3);
  tft.setCursor(8, 62);
  tft.print(String(speed, 1));
  tft.setTextSize(2);
  tft.print(" km/h");

  tft.drawLine(0, 102, TFT_WIDTH - 1, 102, 0x4208);

  tft.setTextSize(1);
  tft.setTextColor(ST77XX_CYAN);
  tft.setCursor(8, 112);
  tft.print("LAT");
  tft.setCursor(128, 112);
  tft.print("LON");

  tft.setTextColor(ST77XX_WHITE);
  tft.setTextSize(2);
  tft.setCursor(8, 128);
  tft.print(valid ? String(gps.location.lat(), 6) : "--");
  tft.setCursor(128, 128);
  tft.print(valid ? String(gps.location.lng(), 6) : "--");

  tft.drawLine(0, 158, TFT_WIDTH - 1, 158, 0x4208);

  tft.setTextSize(1);
  tft.setTextColor(ST77XX_CYAN);
  tft.setCursor(8, 168);
  tft.print("SATS");
  tft.setCursor(68, 168);
  tft.print("ALT");
  tft.setCursor(128, 168);
  tft.print("HDOP");

  tft.setTextColor(ST77XX_WHITE);
  tft.setTextSize(2);
  tft.setCursor(8, 184);
  tft.print(satellites);
  tft.setCursor(68, 184);
  tft.print(String(altitude, 0));
  tft.print("m");
  tft.setCursor(128, 184);
  tft.print(String(hdop, 1));

  tft.setTextSize(1);
  tft.setTextColor(ST77XX_CYAN);
  tft.setCursor(8, 216);
  tft.print("WiFi ");
  tft.setTextColor(staConnected ? ST77XX_GREEN : ST77XX_RED);
  tft.print(staConnected ? WiFi.SSID() : "Setup AP");
}

// --------------------------------- Web page ---------------------------------
const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<meta name="theme-color" content="#0b0f14">
<title>Bike GPS</title>
<link rel="stylesheet" href="https://unpkg.com/leaflet@1.9.4/dist/leaflet.css">
<style>
:root{--bg:#0b0f14;--panel:#131920;--panel2:#1b232c;--line:#28323e;--text:#eef2f6;--muted:#8d9aa8;--go:#2fd27a;--warn:#f5b041;--bad:#ff6363;--route:#2f80ff}
*{box-sizing:border-box;margin:0;padding:0;-webkit-tap-highlight-color:transparent}
html,body{height:100%}
body{font-family:system-ui,-apple-system,"Segoe UI",Roboto,sans-serif;background:var(--bg);color:var(--text);display:flex;flex-direction:column;overflow:hidden;font-size:15px}
button,input,select{font:inherit;color:inherit}
button{cursor:pointer}
.top{display:flex;align-items:center;gap:8px;padding:8px 10px;padding-top:max(8px,env(safe-area-inset-top));background:var(--panel);border-bottom:1px solid var(--line)}
.chip{display:inline-flex;align-items:center;gap:7px;padding:7px 11px;border-radius:999px;background:var(--panel2);font-size:13px;font-weight:650;color:var(--muted);white-space:nowrap;border:0;overflow:hidden;text-overflow:ellipsis;max-width:46vw}
.chip i{width:8px;height:8px;border-radius:50%;background:var(--bad);flex:none}
.chip.ok{color:var(--text)}.chip.ok i{background:var(--go)}.chip.wait i{background:var(--warn)}
.grow{flex:1}
.icon{width:40px;height:40px;flex:none;border-radius:12px;border:1px solid var(--line);background:var(--panel2);display:grid;place-items:center}
.icon svg{width:20px;height:20px;stroke:currentColor;fill:none;stroke-width:2;stroke-linecap:round;stroke-linejoin:round}
#nav{display:none;align-items:center;gap:14px;padding:12px 14px;background:#11683f;color:#fff}
#nav.show{display:flex}
#navArrow{width:54px;height:54px;flex:none;display:grid;place-items:center;background:rgba(255,255,255,.15);border-radius:14px;font-size:28px}
#navArrow svg{width:36px;height:36px;transition:transform .3s}
.navinfo{min-width:0;flex:1}
#navDist{font-size:30px;font-weight:800;line-height:1;font-variant-numeric:tabular-nums}
#navText{font-size:15px;font-weight:600;margin-top:5px;overflow:hidden;text-overflow:ellipsis;display:-webkit-box;-webkit-line-clamp:2;-webkit-box-orient:vertical}
#navEnd{background:rgba(0,0,0,.28);border:0;color:#fff;border-radius:10px;padding:9px 11px;font-weight:700;font-size:13px}
.mapwrap{position:relative;flex:1;min-height:0}
#map{position:absolute;inset:0;background:#d9dde1}
#mapMsg{position:absolute;inset:0;display:none;place-items:center;text-align:center;padding:24px;background:var(--bg);color:var(--muted);z-index:500;line-height:1.55}
#mapMsg.show{display:grid}
#mapMsg b{color:var(--text);display:block;font-size:17px;margin-bottom:6px}
#tileWarn{position:absolute;left:10px;right:10px;top:10px;z-index:600;background:rgba(19,25,32,.94);color:var(--warn);border-radius:12px;padding:10px 12px;font-size:13px;display:none}
.fab{position:absolute;right:12px;bottom:12px;z-index:600;width:48px;height:48px;border-radius:50%;border:0;background:#fff;color:#1b232c;box-shadow:0 4px 14px rgba(0,0,0,.35);display:none;place-items:center}
.fab.show{display:grid}
.fab svg{width:22px;height:22px;stroke:currentColor;fill:none;stroke-width:2.2}
.dash{background:var(--panel);border-top:1px solid var(--line);padding:10px 12px calc(10px + env(safe-area-inset-bottom))}
.stats{display:grid;grid-template-columns:auto 1fr 1fr 1fr 1fr;gap:6px 12px;align-items:end}
.speed{padding-right:6px}
.speed b{font-size:46px;font-weight:800;line-height:.85;font-variant-numeric:tabular-nums}
.speed span{font-size:12px;color:var(--muted);font-weight:700;margin-left:3px}
.stat small{display:block;font-size:11px;color:var(--muted);text-transform:uppercase;letter-spacing:.5px;margin-bottom:2px}
.stat b{font-size:17px;font-variant-numeric:tabular-nums;white-space:nowrap}
@media (max-width:440px){.stats{grid-template-columns:auto 1fr 1fr}.speed{grid-row:span 2}}
.search{display:flex;gap:8px;margin-top:10px}
.search input{flex:1;min-width:0;padding:12px 14px;border-radius:12px;border:1px solid var(--line);background:var(--bg);outline:none}
.search input:focus{border-color:var(--route)}
.btn{padding:12px 16px;border-radius:12px;border:0;background:var(--go);color:#04210f;font-weight:800;white-space:nowrap}
.btn.alt{background:var(--panel2);color:var(--text);border:1px solid var(--line)}
.btn:disabled{opacity:.5}
#results{margin-top:8px;max-height:32vh;overflow:auto;border-radius:12px}
#results:empty{display:none}
#results button{width:100%;text-align:left;padding:11px 12px;background:var(--panel2);border:0;border-bottom:1px solid var(--line);display:block}
#results small{color:var(--muted);display:block;margin-top:2px;font-size:12px}
#msg{font-size:13px;color:var(--muted);margin-top:8px;line-height:1.4}
#msg:empty{display:none}
#msg.err{color:var(--bad)}
#sheet{position:fixed;inset:0;background:rgba(0,0,0,.55);display:none;z-index:1000;align-items:flex-end}
#sheet.show{display:flex}
.sheet{width:100%;max-width:640px;margin:0 auto;max-height:90vh;overflow:auto;background:var(--panel);border-radius:18px 18px 0 0;padding:16px 14px calc(20px + env(safe-area-inset-bottom))}
.sheethead{display:flex;align-items:center;justify-content:space-between}
.sheethead h2{font-size:18px}
.sec{background:var(--panel2);border-radius:14px;padding:14px;margin-top:12px}
.sec h3{font-size:12px;text-transform:uppercase;letter-spacing:.7px;color:var(--muted);margin-bottom:10px}
.row{display:flex;gap:8px;flex-wrap:wrap;margin-top:8px}
.row>*{flex:1;min-width:130px}
.field{padding:12px;border-radius:10px;border:1px solid var(--line);background:var(--bg);outline:none;width:100%}
.saved{display:flex;align-items:center;justify-content:space-between;gap:10px;padding:10px 0;border-bottom:1px solid var(--line)}
.saved:last-child{border-bottom:0}
.saved span{overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.saved em{font-style:normal;color:var(--go);font-size:12px;margin-left:6px}
.saved button{flex:none;background:none;border:1px solid var(--line);border-radius:8px;padding:6px 10px;color:var(--bad);font-size:13px}
#wifiState{font-size:14px;line-height:1.5}
#wifiState a{color:var(--go);font-weight:700}
.note{font-size:13px;color:var(--muted);line-height:1.55;margin-top:10px}
.note b{color:var(--text)}
.note ol{padding-left:18px}
.bars{display:flex;align-items:flex-end;gap:5px;height:84px}
.bar{flex:1;display:flex;flex-direction:column;align-items:center;justify-content:flex-end;height:100%;gap:3px;font-size:10px;color:var(--muted);font-family:ui-monospace,monospace}
.bar div{width:100%;max-width:22px;border-radius:5px 5px 2px 2px;min-height:3px}
.seg{display:flex;background:var(--bg);border-radius:10px;padding:3px;gap:3px}
.seg button{flex:1;padding:9px;border:0;background:none;border-radius:8px;color:var(--muted);font-weight:700}
.seg button.on{background:var(--panel2);color:var(--text)}
.me{width:28px;height:28px;position:relative}
.me .dot{position:absolute;inset:6px;border-radius:50%;background:var(--route);border:3px solid #fff;box-shadow:0 0 0 6px rgba(47,128,255,.25)}
.me .rot{position:absolute;inset:-10px}
.me .dir{position:absolute;left:50%;top:0;margin-left:-7px;width:0;height:0;border-left:7px solid transparent;border-right:7px solid transparent;border-bottom:11px solid var(--route);display:none}
.me.moving .dir{display:block}
.pin{width:22px;height:22px;border-radius:50% 50% 50% 0;background:#e5484d;border:3px solid #fff;transform:rotate(-45deg);box-shadow:0 2px 8px rgba(0,0,0,.4)}
</style>
</head>
<body>
<div class="top">
  <span id="gpsChip" class="chip wait"><i></i><span>Connecting…</span></span>
  <span id="wifiChip" class="chip wait"><i></i><span>Wi-Fi</span></span>
  <span class="grow"></span>
  <button class="icon" id="openSheet" aria-label="Settings"><svg viewBox="0 0 24 24"><circle cx="12" cy="12" r="3"/><path d="M19.4 15a1.7 1.7 0 0 0 .3 1.8l.1.1a2 2 0 1 1-2.8 2.8l-.1-.1a1.7 1.7 0 0 0-1.8-.3 1.7 1.7 0 0 0-1 1.5V21a2 2 0 1 1-4 0v-.1a1.7 1.7 0 0 0-1.1-1.5 1.7 1.7 0 0 0-1.8.3l-.1.1a2 2 0 1 1-2.8-2.8l.1-.1a1.7 1.7 0 0 0 .3-1.8 1.7 1.7 0 0 0-1.5-1H3a2 2 0 1 1 0-4h.1a1.7 1.7 0 0 0 1.5-1.1 1.7 1.7 0 0 0-.3-1.8l-.1-.1a2 2 0 1 1 2.8-2.8l.1.1a1.7 1.7 0 0 0 1.8.3H9a1.7 1.7 0 0 0 1-1.5V3a2 2 0 1 1 4 0v.1a1.7 1.7 0 0 0 1 1.5 1.7 1.7 0 0 0 1.8-.3l.1-.1a2 2 0 1 1 2.8 2.8l-.1.1a1.7 1.7 0 0 0-.3 1.8V9a1.7 1.7 0 0 0 1.5 1H21a2 2 0 1 1 0 4h-.1a1.7 1.7 0 0 0-1.5 1z"/></svg></button>
</div>

<div id="nav">
  <div id="navArrow"></div>
  <div class="navinfo"><div id="navDist">–</div><div id="navText"></div></div>
  <button id="navEnd">End</button>
</div>

<div class="mapwrap">
  <div id="map"></div>
  <div id="tileWarn">Map tiles are not loading. This phone has no internet. Use hotspot mode (⚙ → How to connect).</div>
  <div id="mapMsg"><div><b>Map needs internet on this phone</b>Speed and GPS still work below. To see the map and plan routes, connect the tracker to your phone hotspot: tap ⚙ → How to connect.</div></div>
  <button class="fab" id="recenter" aria-label="Follow my position"><svg viewBox="0 0 24 24"><circle cx="12" cy="12" r="4"/><path d="M12 2v3M12 19v3M2 12h3M19 12h3"/></svg></button>
</div>

<div class="dash">
  <div class="stats">
    <div class="speed"><b id="speed">0</b><span>km/h</span></div>
    <div class="stat"><small>Sats</small><b id="sats">0</b></div>
    <div class="stat"><small>Alt</small><b id="alt">–</b></div>
    <div class="stat"><small>Left</small><b id="left">–</b></div>
    <div class="stat"><small>ETA</small><b id="eta">–</b></div>
  </div>
  <form class="search" id="searchForm" autocomplete="off">
    <input id="q" type="search" placeholder="Where to? (place, address or lat,lng)" aria-label="Destination" enterkeyhint="search">
    <button class="btn" id="goBtn" type="submit">Go</button>
  </form>
  <div id="results"></div>
  <div id="msg">Tip: long-press on the map to drop a destination.</div>
</div>

<div id="sheet">
  <div class="sheet">
    <div class="sheethead"><h2>Settings</h2><button class="btn alt" id="closeSheet">Done</button></div>

    <div class="sec">
      <h3>Wi-Fi</h3>
      <div id="wifiState">Loading…</div>
      <div id="savedList" style="margin-top:8px"></div>
      <form id="wifiForm">
        <div class="row">
          <select id="netList" class="field" aria-label="Nearby networks"><option value="">Tap Scan to find networks</option></select>
          <button class="btn alt" type="button" id="scanBtn" style="flex:0 0 auto;min-width:0">Scan</button>
        </div>
        <div class="row">
          <input id="ssid" class="field" maxlength="32" placeholder="Wi-Fi / hotspot name" required>
          <input id="pass" class="field" type="password" maxlength="64" placeholder="Password (blank if open)">
        </div>
        <div class="row"><button class="btn" id="saveBtn" type="submit">Save &amp; connect</button></div>
      </form>
      <div class="note" id="wifiNote"></div>
    </div>

    <div class="sec">
      <h3>How to connect on the bike</h3>
      <div class="note" style="margin-top:0"><ol>
        <li>Join <b>Bike-GPS-Tracker</b> (password 12345678) and open <b>192.168.4.1</b>.</li>
        <li>Under Wi-Fi above, save your <b>phone hotspot</b> name and password. The tracker remembers it.</li>
        <li>Turn on the phone hotspot. The tracker joins it by itself, now and after every power-up.</li>
        <li>Open <b>http://bikegps.local</b>, or the IP shown above (the hotspot's connected-devices list shows "bikegps"). Bookmark it.</li>
      </ol>On the hotspot your phone keeps mobile data, so the map, search and routing work. On the Bike-GPS-Tracker network there is no internet, so you only get speed and GPS.</div>
    </div>

    <div class="sec">
      <h3>Navigation</h3>
      <div class="seg" id="voiceSeg"><button data-v="1">Voice on</button><button data-v="0">Voice off</button></div>
      <div class="seg" id="styleSeg" style="margin-top:8px"><button data-v="day">Day map</button><button data-v="night">Night map</button></div>
      <div class="note">Routes use cycling directions. Keep the screen awake while riding: raise the phone's screen timeout.</div>
    </div>

    <div class="sec">
      <h3>Satellites <span id="inview" style="float:right;text-transform:none;letter-spacing:0"></span></h3>
      <div class="bars" id="bars"><div class="note" style="margin:auto">Waiting for satellites. Go outside under open sky.</div></div>
      <div class="note">Bars show signal strength (dB). You need 4 or more satellites locked for a fix. <span id="chars"></span></div>
    </div>
  </div>
</div>

<script src="https://unpkg.com/leaflet@1.9.4/dist/leaflet.js"></script>
<script>
const $ = id => document.getElementById(id);
const store = {
  get(k, d) { try { const v = localStorage.getItem(k); return v === null ? d : v; } catch (e) { return d; } },
  set(k, v) { try { localStorage.setItem(k, v); } catch (e) {} }
};

// ---------- formatting ----------
function fmtDist(m) {
  if (m == null || !isFinite(m)) return '–';
  if (m < 1000) return (m < 100 ? Math.round(m / 5) * 5 : Math.round(m / 10) * 10) + ' m';
  return (m / 1000).toFixed(m < 10000 ? 1 : 0) + ' km';
}
function fmtTime(s) {
  if (s == null || !isFinite(s)) return '–';
  const m = Math.max(1, Math.round(s / 60));
  return m < 60 ? m + ' min' : Math.floor(m / 60) + 'h ' + (m % 60) + 'm';
}
function msg(text, err) { const el = $('msg'); el.textContent = text || ''; el.className = err ? 'err' : ''; }
function chip(id, cls, text) { const c = $(id); c.className = 'chip ' + cls; c.lastElementChild.textContent = text; }
function netError(e) {
  if (e && (e.name === 'TypeError' || e.name === 'AbortError'))
    return 'No internet on this phone. Search and routes need it. Tap ⚙ → How to connect.';
  return (e && e.message) || 'Something went wrong. Try again.';
}
async function fetchJson(url, opts = {}, timeoutMs = 10000) {
  const ctrl = new AbortController();
  const t = setTimeout(() => ctrl.abort(), timeoutMs);
  try {
    const r = await fetch(url, Object.assign({ signal: ctrl.signal, cache: 'no-store' }, opts));
    let data = null;
    try { data = await r.json(); } catch (e) {}
    if (!r.ok) throw new Error((data && data.error) || ('Request failed (' + r.status + ')'));
    return data;
  } finally { clearTimeout(t); }
}

// ---------- geometry (metres) ----------
const R = 6371000, toRad = d => d * Math.PI / 180;
function haversine(a, b) {
  const dLat = toRad(b[0] - a[0]), dLng = toRad(b[1] - a[1]);
  const h = Math.sin(dLat / 2) ** 2 + Math.cos(toRad(a[0])) * Math.cos(toRad(b[0])) * Math.sin(dLng / 2) ** 2;
  return 2 * R * Math.asin(Math.sqrt(h));
}
// distance from p to segment ab, plus fraction t along it
function segDist(p, a, b) {
  const k = Math.cos(toRad(p[0]));
  const ax = (a[1] - p[1]) * k, ay = a[0] - p[0], bx = (b[1] - p[1]) * k, by = b[0] - p[0];
  const dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
  let t = len2 ? -(ax * dx + ay * dy) / len2 : 0;
  t = Math.max(0, Math.min(1, t));
  const x = ax + t * dx, y = ay + t * dy;
  return { d: Math.sqrt(x * x + y * y) * R * Math.PI / 180, t };
}

// ---------- map ----------
const hasMap = typeof L !== 'undefined';
let map = null, tiles = null, meMarker = null, trail = null, destMarker = null, routeLayer = null;
let follow = true, centered = false, tileErrors = 0, tileOk = false;
const TILE = {
  day: ['https://{s}.basemaps.cartocdn.com/rastertiles/voyager/{z}/{x}/{y}{r}.png', '&copy; OpenStreetMap &copy; CARTO'],
  night: ['https://{s}.basemaps.cartocdn.com/dark_all/{z}/{x}/{y}{r}.png', '&copy; OpenStreetMap &copy; CARTO']
};
function setStyle(name) {
  if (!TILE[name]) name = 'day';
  store.set('style', name);
  document.querySelectorAll('#styleSeg button').forEach(b => b.classList.toggle('on', b.dataset.v === name));
  if (!map) return;
  if (tiles) map.removeLayer(tiles);
  tiles = L.tileLayer(TILE[name][0], { maxZoom: 20, subdomains: 'abcd', attribution: TILE[name][1] }).addTo(map);
  tiles.on('tileload', () => { tileOk = true; $('tileWarn').style.display = 'none'; });
  tiles.on('tileerror', () => { if (!tileOk && ++tileErrors > 4) $('tileWarn').style.display = 'block'; });
}
if (hasMap) {
  map = L.map('map', { zoomControl: false }).setView([22.5, 79], 5);
  setStyle(store.get('style', 'day'));
  trail = L.polyline([], { color: '#2f80ff', weight: 3, opacity: .45 }).addTo(map);
  map.on('dragstart', () => { follow = false; $('recenter').classList.add('show'); });
  map.on('contextmenu', e => setDestination(e.latlng.lat, e.latlng.lng, 'Dropped pin'));
  setTimeout(() => map.invalidateSize(), 200);
  window.addEventListener('resize', () => map.invalidateSize());
} else {
  $('mapMsg').classList.add('show');
  document.querySelectorAll('#styleSeg button').forEach(b => b.classList.toggle('on', b.dataset.v === store.get('style', 'day')));
}
$('recenter').onclick = () => {
  follow = true; $('recenter').classList.remove('show');
  if (map && pos) map.setView(pos, Math.max(map.getZoom(), 17));
};

// ---------- live GPS ----------
let pos = null, gpsFails = 0, lastTrail = null;
function updateMe(d) {
  if (!map) return;
  const moving = d.speed >= 3 && d.course >= 0;
  if (!meMarker) {
    const icon = L.divIcon({ className: '', iconSize: [28, 28], iconAnchor: [14, 14],
      html: '<div class="me"><div class="rot"><div class="dir"></div></div><div class="dot"></div></div>' });
    meMarker = L.marker(pos, { icon, zIndexOffset: 1000, interactive: false }).addTo(map);
  } else meMarker.setLatLng(pos);
  const el = meMarker.getElement();
  if (el) {
    el.firstChild.classList.toggle('moving', moving);
    if (moving) el.querySelector('.rot').style.transform = 'rotate(' + d.course + 'deg)';
  }
  if (!lastTrail || haversine(lastTrail, pos) > 8) {
    lastTrail = pos; trail.addLatLng(pos);
    const ll = trail.getLatLngs(); if (ll.length > 1500) trail.setLatLngs(ll.slice(-1200));
  }
  if (!centered) { map.setView(pos, 17); centered = true; }
  else if (follow) map.panTo(pos, { animate: true, duration: .5 });
}
function renderBars(d) {
  $('inview').textContent = d.in_view ? d.in_view + ' GPS in view' : '';
  $('chars').textContent = 'Data from GPS: ' + d.chars + ' bytes.';
  if (!d.signals || !d.signals.length) return;
  $('bars').innerHTML = d.signals.map(s => {
    const pct = Math.min(100, Math.round(s.snr / 50 * 100));
    const col = s.snr >= 30 ? 'var(--go)' : s.snr >= 20 ? 'var(--warn)' : 'var(--bad)';
    return `<div class="bar"><span>${s.snr}</span><div style="height:${pct}%;background:${col}"></div><span>${s.prn}</span></div>`;
  }).join('');
}
async function pollGps() {
  try {
    const d = await fetchJson('/gps', {}, 2500);
    gpsFails = 0;
    $('sats').textContent = d.sats;
    renderBars(d);
    if (d.valid) {
      pos = [d.lat, d.lng];
      $('speed').textContent = d.speed < 1.5 ? 0 : Math.round(d.speed);
      $('alt').textContent = Math.round(d.alt) + ' m';
      chip('gpsChip', 'ok', 'GPS · ' + d.sats + ' sats');
      updateMe(d);
      if (dest && !route && !routing) planRoute();
      if (route) updateNav();
    } else {
      pos = null;
      $('speed').textContent = 0;
      chip('gpsChip', 'wait', d.chars > 0 ? 'Finding GPS · ' + (d.in_view || 0) + ' in view' : 'No data from GPS');
    }
  } catch (e) {
    if (++gpsFails >= 3) chip('gpsChip', 'bad', 'Tracker offline');
  } finally { setTimeout(pollGps, 1000); }
}

// ---------- destination search ----------
let dest = null;
function setDestination(lat, lng, label) {
  dest = { lat, lng, label };
  $('results').innerHTML = '';
  $('q').value = label;
  if (map) {
    if (destMarker) map.removeLayer(destMarker);
    destMarker = L.marker([lat, lng], { icon: L.divIcon({ className: '', html: '<div class="pin"></div>', iconSize: [22, 22], iconAnchor: [11, 22] }) }).addTo(map);
  }
  clearRoute(false);
  if (pos) planRoute();
  else { msg('Destination set. The route will start as soon as GPS has a fix.'); if (map) map.setView([lat, lng], 15); }
}
$('searchForm').addEventListener('submit', async e => {
  e.preventDefault();
  const q = $('q').value.trim();
  if (!q) return;
  $('q').blur();
  const ll = q.match(/^\s*(-?\d{1,2}(?:\.\d+)?)\s*,\s*(-?\d{1,3}(?:\.\d+)?)\s*$/);
  if (ll) return setDestination(+ll[1], +ll[2], ll[1] + ', ' + ll[2]);
  $('goBtn').disabled = true; msg('Searching…');
  try {
    let url = 'https://nominatim.openstreetmap.org/search?format=jsonv2&limit=6&accept-language=' +
      encodeURIComponent(navigator.language || 'en') + '&q=' + encodeURIComponent(q);
    if (pos) url += `&viewbox=${pos[1] - .6},${pos[0] + .6},${pos[1] + .6},${pos[0] - .6}`;
    const places = await fetchJson(url);
    if (!places || !places.length) throw new Error('No place found. Try adding the city name.');
    const box = $('results'); box.innerHTML = '';
    places.forEach(p => {
      const b = document.createElement('button');
      const parts = (p.display_name || '').split(', ');
      const name = p.name || parts[0] || q;
      const lat = +p.lat, lng = +p.lon;
      b.textContent = name;
      const s = document.createElement('small');
      s.textContent = (pos ? fmtDist(haversine(pos, [lat, lng])) + ' · ' : '') + parts.slice(1, 4).join(', ');
      b.append(s);
      b.onclick = () => setDestination(lat, lng, name);
      box.append(b);
    });
    msg('Pick a result.');
  } catch (err) { msg(netError(err), true); }
  finally { $('goBtn').disabled = false; }
});

// ---------- routing & turn-by-turn ----------
let route = null, routing = false, lastRouteAt = 0, offCount = 0, spoken = {};
async function fetchRoute(from, to) {
  const c = `${from[1]},${from[0]};${to.lng},${to.lat}`, qs = '?overview=full&geometries=geojson&steps=true';
  const urls = [
    'https://routing.openstreetmap.de/routed-bike/route/v1/driving/' + c + qs,  // cycling
    'https://router.project-osrm.org/route/v1/driving/' + c + qs              // fallback
  ];
  let lastErr;
  for (const u of urls) {
    try {
      const j = await fetchJson(u, {}, 15000);
      if (j && j.code === 'Ok' && j.routes && j.routes.length) return j.routes[0];
      lastErr = new Error('No route found to this place.');
    } catch (e) { lastErr = e; }
  }
  throw lastErr;
}
function prepare(r) {
  const pts = r.geometry.coordinates.map(c => [c[1], c[0]]);
  const cum = [0];
  for (let i = 1; i < pts.length; i++) cum.push(cum[i - 1] + haversine(pts[i - 1], pts[i]));
  const steps = [];
  let from = 0;
  r.legs.forEach(leg => leg.steps.forEach(s => {
    const loc = [s.maneuver.location[1], s.maneuver.location[0]];
    let best = from, bd = Infinity;
    for (let i = from; i < pts.length; i++) {
      const d = haversine(loc, pts[i]);
      if (d < bd) { bd = d; best = i; }
      if (bd < 1 && i > best + 3) break;
    }
    from = best;
    steps.push({ s, at: cum[best] });
  }));
  return { pts, cum, steps, total: cum[cum.length - 1], dur: r.duration, idx: 0, progress: 0 };
}
async function planRoute() {
  if (!dest || !pos || routing) return;
  routing = true; lastRouteAt = Date.now();
  msg('Finding a cycling route…');
  try {
    const r = await fetchRoute(pos, dest);
    route = prepare(r); offCount = 0; spoken = {};
    if (map) {
      if (routeLayer) map.removeLayer(routeLayer);
      routeLayer = L.layerGroup([
        L.polyline(route.pts, { color: '#0b3d91', weight: 9, opacity: .5 }),
        L.polyline(route.pts, { color: '#2f80ff', weight: 6, opacity: .95 })
      ]).addTo(map);
      if (follow) { map.fitBounds(L.latLngBounds(route.pts), { padding: [30, 30] }); setTimeout(() => { if (follow && pos) map.setView(pos, 17); }, 2500); }
    }
    $('nav').classList.add('show');
    msg('Route: ' + fmtDist(route.total) + ', about ' + fmtTime(route.dur) + '.');
    updateNav();
    say('Route started. ' + fmtDist(route.total).replace('km', 'kilometres').replace(' m', ' metres') + ' to go.');
  } catch (e) { msg(netError(e), true); }
  finally { routing = false; }
}
function clearRoute(all) {
  route = null; $('nav').classList.remove('show');
  if (map && routeLayer) { map.removeLayer(routeLayer); routeLayer = null; }
  $('left').textContent = '–'; $('eta').textContent = '–';
  if (all) {
    dest = null; $('q').value = '';
    if (map && destMarker) { map.removeLayer(destMarker); destMarker = null; }
    msg('');
  }
}
$('navEnd').onclick = () => clearRoute(true);

const TURN = { 'uturn': 180, 'sharp right': 135, 'right': 90, 'slight right': 45, 'straight': 0, 'slight left': -45, 'left': -90, 'sharp left': -135 };
function instruction(s) {
  const m = s.maneuver, mod = m.modifier || '', road = s.name ? ' onto ' + s.name : '';
  switch (m.type) {
    case 'arrive': return 'Arrive at destination';
    case 'depart': return 'Start' + (s.name ? ' on ' + s.name : '');
    case 'roundabout': case 'rotary':
      return m.exit ? `At the roundabout, take exit ${m.exit}${road}` : 'Enter the roundabout' + road;
    case 'exit roundabout': case 'exit rotary': return 'Exit the roundabout' + road;
    case 'fork': return 'Keep ' + (mod.includes('left') ? 'left' : 'right') + road;
    case 'merge': return 'Merge' + (mod ? ' ' + mod.replace('slight ', '') : '') + road;
    default:
      if (mod === 'uturn') return 'Make a U-turn' + road;
      if (mod === 'straight' || !mod) return 'Continue straight' + road;
      return 'Turn ' + mod + road;
  }
}
function arrowHtml(s) {
  const m = s.maneuver;
  if (m.type === 'arrive') return '🏁';
  if (m.type === 'roundabout' || m.type === 'rotary') return '⟳';
  const a = TURN[m.modifier] ?? 0;
  return `<svg viewBox="0 0 24 24" style="transform:rotate(${a}deg)"><path d="M12 21V5M5 11l7-7 7 7" fill="none" stroke="#fff" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round"/></svg>`;
}
function updateNav() {
  if (!route || !pos) return;
  const { pts, cum } = route;
  // nearest point on the route, searching near the last known spot first
  let best = { d: Infinity, i: 0, t: 0 };
  const scan = (a, b) => { for (let i = Math.max(0, a); i < Math.min(pts.length - 1, b); i++) { const r = segDist(pos, pts[i], pts[i + 1]); if (r.d < best.d) best = { d: r.d, i, t: r.t }; } };
  scan(route.idx - 10, route.idx + 400);
  if (best.d > 40) scan(0, pts.length);
  if (pts.length < 2) best = { d: haversine(pos, pts[0]), i: 0, t: 0 };
  route.idx = best.i;
  const progress = cum[best.i] + (pts.length > 1 ? best.t * (cum[best.i + 1] - cum[best.i]) : 0);
  const remaining = Math.max(0, route.total - progress);

  // off route? re-plan
  if (best.d > 45) {
    if (++offCount >= 4 && Date.now() - lastRouteAt > 15000) {
      msg('Off route. Recalculating…'); say('Recalculating');
      route = null; planRoute(); return;
    }
  } else offCount = 0;

  if (remaining < 25) {
    $('navArrow').innerHTML = '🏁'; $('navDist').textContent = 'Arrived';
    $('navText').textContent = dest ? dest.label : '';
    $('left').textContent = '0 m'; $('eta').textContent = '–';
    if (!spoken.arrived) { spoken.arrived = true; say('You have arrived'); }
    return;
  }
  const next = route.steps.find(x => x.at > progress + 8) || route.steps[route.steps.length - 1];
  const toNext = Math.max(0, next.at - progress);
  const text = instruction(next.s);
  $('navArrow').innerHTML = arrowHtml(next.s);
  $('navDist').textContent = fmtDist(toNext);
  $('navText').textContent = text;
  $('left').textContent = fmtDist(remaining);
  $('eta').textContent = fmtTime(route.dur * remaining / Math.max(1, route.total));

  const key = route.steps.indexOf(next);
  if (toNext > 120 && !spoken['far' + key] && key !== route.steps.length - 1) {
    spoken['far' + key] = true;
    if (toNext < 1500) say('In ' + fmtDist(toNext).replace('km', 'kilometres').replace(' m', ' metres') + ', ' + text);
  } else if (toNext <= 60 && !spoken['near' + key]) {
    spoken['near' + key] = true; say(text);
  }
}

// ---------- voice ----------
function voiceOn() { return store.get('voice', '1') === '1'; }
function say(t) {
  if (!voiceOn() || !('speechSynthesis' in window)) return;
  try { speechSynthesis.cancel(); const u = new SpeechSynthesisUtterance(t); u.rate = 1; speechSynthesis.speak(u); } catch (e) {}
}
function setSeg(id, val) { document.querySelectorAll('#' + id + ' button').forEach(b => b.classList.toggle('on', b.dataset.v === val)); }
setSeg('voiceSeg', store.get('voice', '1'));
document.querySelectorAll('#voiceSeg button').forEach(b => b.onclick = () => { store.set('voice', b.dataset.v); setSeg('voiceSeg', b.dataset.v); if (b.dataset.v === '1') say('Voice on'); });
document.querySelectorAll('#styleSeg button').forEach(b => b.onclick = () => { setStyle(b.dataset.v); setSeg('styleSeg', b.dataset.v); });

// ---------- Wi-Fi ----------
const onSetupAp = location.hostname === '192.168.4.1';
function savedRow(name, active) {
  const row = document.createElement('div'); row.className = 'saved';
  const s = document.createElement('span'); s.textContent = name;
  if (active) { const em = document.createElement('em'); em.textContent = 'connected'; s.append(em); }
  const b = document.createElement('button'); b.type = 'button'; b.textContent = 'Forget';
  b.onclick = async () => {
    if (!confirm('Forget "' + name + '"?')) return;
    try { await fetchJson('/wifi/forget', { method: 'POST', body: new URLSearchParams({ ssid: name }) }); refreshWifi(); }
    catch (e) { $('wifiNote').textContent = e.message; }
  };
  row.append(s, b); return row;
}
async function refreshWifi() {
  try {
    const w = await fetchJson('/wifi/status', {}, 3000);
    const st = $('wifiState');
    st.textContent = '';
    if (w.state === 'connected') {
      chip('wifiChip', 'ok', w.ssid);
      st.append('Connected to ', Object.assign(document.createElement('b'), { textContent: w.ssid }), '. On a phone joined to it, open ');
      const a = document.createElement('a'); a.href = 'http://' + w.ip + '/'; a.textContent = w.ip; st.append(a);
      st.append(' or ');
      const a2 = document.createElement('a'); a2.href = 'http://' + w.host + '.local/'; a2.textContent = w.host + '.local'; st.append(a2, '.');
    } else if (w.state === 'connecting') {
      chip('wifiChip', 'wait', 'Joining…');
      st.textContent = 'Connecting to "' + w.ssid + '"…';
    } else if (w.state === 'failed') {
      chip('wifiChip', 'bad', 'Wi-Fi failed');
      st.textContent = 'Could not join "' + w.ssid + '". Check the name and password, and that it is 2.4 GHz. The tracker keeps retrying.';
    } else if (w.state === 'searching') {
      chip('wifiChip', 'wait', 'Wi-Fi: waiting');
      st.textContent = 'Saved networks are not in range yet. The tracker keeps trying automatically.' + (w.last_ip ? ' Last address: ' + w.last_ip : '');
    } else {
      chip('wifiChip', onSetupAp ? 'wait' : 'ok', onSetupAp ? 'Setup network' : 'Wi-Fi');
      st.textContent = 'No saved Wi-Fi yet. Add your phone hotspot below.';
    }
    const list = $('savedList'); list.textContent = '';
    (w.saved || []).forEach(n => list.append(savedRow(n, w.state === 'connected' && n === w.ssid)));
  } catch (e) { chip('wifiChip', 'bad', 'Wi-Fi ?'); }
}
async function scanWifi() {
  const btn = $('scanBtn'), list = $('netList');
  btn.disabled = true; list.replaceChildren(new Option('Scanning…', ''));
  try {
    let r; const end = Date.now() + 20000;
    do {
      r = await fetchJson('/wifi/scan', {}, 5000);
      if (r.state === 'scanning') await new Promise(res => setTimeout(res, 700));
    } while (r.state === 'scanning' && Date.now() < end);
    if (r.state === 'scanning') throw new Error('Scan timed out. Tap Scan again.');
    const seen = new Set(), nets = (r.networks || []).filter(n => n.ssid && !seen.has(n.ssid) && seen.add(n.ssid)).sort((a, b) => b.rssi - a.rssi);
    list.replaceChildren(new Option(nets.length ? 'Choose a network (' + nets.length + ' found)' : 'None found. Type the name below.', ''));
    nets.forEach(n => list.append(new Option(`${n.ssid}  ·  ${n.rssi > -60 ? 'strong' : n.rssi > -75 ? 'ok' : 'weak'}${n.secure ? '' : '  ·  open'}`, n.ssid)));
  } catch (e) { list.replaceChildren(new Option(e.message || 'Scan failed', '')); }
  finally { btn.disabled = false; }
}
$('scanBtn').onclick = scanWifi;
$('netList').onchange = e => { if (e.target.value) { $('ssid').value = e.target.value; $('pass').focus(); } };
$('wifiForm').addEventListener('submit', async e => {
  e.preventDefault();
  const btn = $('saveBtn'); btn.disabled = true;
  $('wifiNote').textContent = 'Saving…';
  try {
    await fetchJson('/wifi/save', { method: 'POST', body: new URLSearchParams({ ssid: $('ssid').value.trim(), password: $('pass').value }) });
    $('pass').value = '';
    $('wifiNote').textContent = onSetupAp
      ? 'Saved. Your phone may drop off Bike-GPS-Tracker for a few seconds while the tracker switches channel. Rejoin it if needed.'
      : 'Saved. Connecting…';
    refreshWifi();
  } catch (err) { $('wifiNote').textContent = err.message || 'Could not save.'; }
  finally { btn.disabled = false; }
});

// ---------- sheet ----------
$('openSheet').onclick = () => { $('sheet').classList.add('show'); refreshWifi(); };
$('closeSheet').onclick = () => $('sheet').classList.remove('show');
$('sheet').onclick = e => { if (e.target.id === 'sheet') $('sheet').classList.remove('show'); };

pollGps();
refreshWifi();
setInterval(refreshWifi, 4000);
</script>
</body>
</html>
)rawliteral";

// ------------------------------- HTTP handlers ------------------------------
void handleRoot() { server.send_P(200, "text/html", INDEX_HTML); }

void handleApiGps() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", getGpsJson());
}

void handleWifiSave() {
  if (!server.hasArg("ssid")) { sendJsonError(400, "Wi-Fi name is required."); return; }
  String ssid = server.arg("ssid");
  String pass = server.hasArg("password") ? server.arg("password") : "";
  String err = credentialError(ssid, pass);
  if (err.length()) { sendJsonError(400, err); return; }
  server.send(202, "application/json", "{\"state\":\"connecting\"}");
  saveNetwork(ssid, pass);   // after replying: switching channel may drop the phone
}

void handleWifiForget() {
  if (!server.hasArg("ssid")) { sendJsonError(400, "Wi-Fi name is required."); return; }
  forgetNetwork(server.arg("ssid"));
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleWifiStatus() {
  const char* state;
  String ssid;
  if (staConnected) { state = "connected"; ssid = WiFi.SSID(); }
  else if (attempting) { state = "connecting"; ssid = attemptSsid; }
  else if (userAttemptFailed) { state = "failed"; ssid = attemptSsid; }
  else if (savedCount > 0) { state = "searching"; }
  else { state = "none"; }

  String json = "{\"state\":\"";
  json += state;
  json += "\",\"ssid\":";
  appendJsonString(json, ssid);
  json += ",\"ip\":\"" + (staConnected ? WiFi.localIP().toString() : String("")) + "\"";
  json += ",\"rssi\":" + String(staConnected ? WiFi.RSSI() : 0);
  json += ",\"ap_ip\":\"" + WiFi.softAPIP().toString() + "\"";
  json += ",\"ap_clients\":" + String(WiFi.softAPgetStationNum());
  json += ",\"host\":\"" + String(HOSTNAME) + "\"";
  json += ",\"last_ip\":\"" + lastIp + "\"";
  json += ",\"saved\":[";
  for (int i = 0; i < savedCount; i++) {
    if (i) json += ',';
    appendJsonString(json, saved[i].ssid);
  }
  json += "]}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

void handleWifiScan() {
  // A connection attempt blocks scanning, so pause auto-connect while the user scans.
  if (attempting && !staConnected) {
    attempting = false;
    WiFi.disconnect(false);
  }
  nextAttemptAt = millis() + 20000;

  int scanCount = WiFi.scanComplete();
  if (scanCount == WIFI_SCAN_RUNNING) {
    server.send(200, "application/json", "{\"state\":\"scanning\"}");
    return;
  }
  if (scanCount == WIFI_SCAN_FAILED) {
    WiFi.scanDelete();
    if (WiFi.scanNetworks(true, false) == WIFI_SCAN_FAILED) {
      sendJsonError(500, "Could not start a Wi-Fi scan. Try again.");
      return;
    }
    server.send(200, "application/json", "{\"state\":\"scanning\"}");
    return;
  }

  String json;
  json.reserve(40 + scanCount * 80);
  json = "{\"state\":\"complete\",\"networks\":[";
  for (int i = 0; i < scanCount; i++) {
    if (i > 0) json += ',';
    json += "{\"ssid\":";
    appendJsonString(json, WiFi.SSID(i));
    json += ",\"rssi\":" + String(WiFi.RSSI(i));
    json += ",\"secure\":";
    json += WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "false" : "true";
    json += '}';
  }
  json += "]}";
  WiFi.scanDelete();
  nextAttemptAt = millis() + 2000;
  server.send(200, "application/json", json);
}

void handleNotFound() {
  server.sendHeader("Location", "/");
  server.send(302, "text/plain", "");
}

// ------------------------- Serial (USB dashboard) --------------------------
String serialLine;

void handleSerialLine(String line) {
  if (line.startsWith("WIFI:")) {
    String rest = line.substring(5);
    if (rest == "FORGET") {
      savedCount = 0;
      storeSaved();
      WiFi.disconnect(false);
      attempting = false;
      staConnected = false;
      Serial.println("[WIFI] All saved networks removed");
      return;
    }
    int comma = rest.indexOf(',');
    String ssid = comma < 0 ? rest : rest.substring(0, comma);
    String pass = comma < 0 ? "" : rest.substring(comma + 1);
    String err = credentialError(ssid, pass);
    if (err.length()) { Serial.println("[WIFI] " + err); return; }
    saveNetwork(ssid, pass);
  } else if (line == "IP?") {
    if (staConnected) Serial.println("[IP] http://" + WiFi.localIP().toString() + "/");
    else Serial.println("[WIFI] Not connected. Setup network: http://" + WiFi.softAPIP().toString() + "/");
  }
}

void serialTick() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r') continue;
    if (c == '\n') { handleSerialLine(serialLine); serialLine = ""; }
    else if (serialLine.length() < 200) serialLine += c;
  }
}

// ------------------------------- setup / loop -------------------------------
void setup() {
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);

  Serial.begin(115200);
  Serial1.begin(GPS_BAUD, SERIAL_8N1, GPS_RX, GPS_TX);
  delay(300);
  Serial.println("\n[BOOT] Bike GPS starting");
  initDisplay();

  loadSaved();
  Serial.printf("[WIFI] %d saved network(s)\n", savedCount);

  WiFi.persistent(false);         // we keep our own list in Preferences
  WiFi.setHostname(HOSTNAME);     // must be before WiFi.mode()
  WiFi.mode(WIFI_AP_STA);
  WiFi.setAutoReconnect(false);   // wifiTick() handles reconnecting
  WiFi.softAP(AP_SSID, AP_PASS, 6);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);  // helps many C3 SuperMini boards with weak antennas

  if (MDNS.begin(HOSTNAME)) MDNS.addService("http", "tcp", 80);

  server.on("/", handleRoot);
  server.on("/gps", handleApiGps);
  server.on("/wifi/save", HTTP_POST, handleWifiSave);
  server.on("/wifi/connect", HTTP_POST, handleWifiSave);   // old name still works
  server.on("/wifi/forget", HTTP_POST, handleWifiForget);
  server.on("/wifi/status", HTTP_GET, handleWifiStatus);
  server.on("/wifi/scan", HTTP_GET, handleWifiScan);
  server.onNotFound(handleNotFound);
  server.begin();

  Serial.println("[WIFI] Setup network: " + String(AP_SSID) + " -> http://" + WiFi.softAPIP().toString() + "/");
  nextAttemptAt = millis();       // try saved networks right away
}

void loop() {
  while (Serial1.available() > 0) {
    gps.encode(static_cast<char>(Serial1.read()));
    if (sat1Snr.isUpdated()) recordSnr(sat1Prn.value(), sat1Snr.value());
    if (sat2Snr.isUpdated()) recordSnr(sat2Prn.value(), sat2Snr.value());
    if (sat3Snr.isUpdated()) recordSnr(sat3Prn.value(), sat3Snr.value());
    if (sat4Snr.isUpdated()) recordSnr(sat4Prn.value(), sat4Snr.value());
  }

  static unsigned long lastTick = 0;
  if (millis() - lastTick >= 1000) {
    lastTick = millis();
    bool valid = gps.location.isValid() && gps.location.age() < 5000;
    static bool ledState = false;
    if (valid) digitalWrite(LED_PIN, LOW);            // solid = GPS fix
    else { ledState = !ledState; digitalWrite(LED_PIN, ledState ? LOW : HIGH); }  // blink = searching
    Serial.print("[DATA] ");
    Serial.println(getGpsJson());
    updateDisplay();
  }

  serialTick();
  wifiTick();
  server.handleClient();
}