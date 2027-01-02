// =====================================================================
//  Bike GPS Navigator  –  ESP32-C3 Super Mini + NEO-6M + GC9A01
//
//  The DEVICE joins a saved Wi-Fi, or makes its own network ("direct
//  link") that the phone joins while keeping its mobile data. Open the
//  address shown on the round screen (or scan its QR code) on the phone,
//  search a destination, and the phone computes the route + street map
//  and uploads it. The device then navigates on its own (works even if
//  the phone screen is off); the route survives power cycles.
// =====================================================================
#include <Arduino.h>
#include "config.h"
#include "app.h"
#include "gps.h"
#include "net.h"
#include "https.h"
#include "overland.h"
#include "ui.h"

// ---------------------------------------------------------------- button
static bool btnDown = false;
static uint32_t btnSince = 0;

static void handleButton() {
  bool down = digitalRead(BUTTON_PIN) == LOW;
  uint32_t now = millis();
  if (down && !btnDown) { btnDown = true; btnSince = now; }
  if (down) { app.holdMs = now - btnSince; return; }
  if (!btnDown) return;
  // released
  btnDown = false;
  uint32_t held = now - btnSince;
  app.holdMs = 0;
  if (held < 40) return; // bounce
  if (held >= 6000) {
    netStartSetup();
  } else if (held >= 1000) {
    app.zoom = (app.zoom + 1) % ZOOM_COUNT;
    char t[24];
    if (app.zoom == 0) snprintf(t, sizeof(t), "Zoom: auto");
    else snprintf(t, sizeof(t), "Zoom: %u m", ZOOM_LEVELS[app.zoom]);
    appToast(t, 0, 1500);
    if (app.view != VIEW_NAV) app.view = VIEW_NAV;
    appSaveUi();
  } else {
    app.view = (app.view + 1) % VIEW_COUNT;
    appSaveUi();
  }
}

// ---------------------------------------------------------------- USB serial
// Commands (115200 baud, newline terminated):
//   IP?              print the device address
//   WIFI:ssid,pass   save a network (pass may be empty)
//   WIFI:FORGET      remove all saved networks (starts setup hotspot)
//   SETUP            start the setup hotspot
//   DIRECT           start the direct link now
//   CLEAR            end navigation
//   GPS?             say what is wrong with the GPS module
//   GPSRAW           show / hide the raw output of the GPS module
// Every second the device prints "[DATA] {json}" for the USB dashboard.
static char cmdBuf[128];
static size_t cmdLen = 0;

static void handleCommand(char *c) {
  if (!strcmp(c, "IP?")) netPrintIp();
  else if (!strcmp(c, "WIFI:FORGET")) netForgetAll();
  else if (!strncmp(c, "WIFI:", 5)) {
    char *ssid = c + 5;
    char *comma = strchr(ssid, ',');
    const char *pass = "";
    if (comma) { *comma = 0; pass = comma + 1; }
    if (!netAddWifi(ssid, pass)) Serial.println("[WIFI] Invalid network name");
  } else if (!strcmp(c, "SETUP")) netStartSetup();
  else if (!strcmp(c, "DIRECT")) netStartDirect();
  else if (!strcmp(c, "CLEAR")) { appClearRoute(); Serial.println("[NAV] route cleared"); }
  else if (!strcmp(c, "GPS?")) {
    Serial.printf("[GPS] %s (%lu bytes, %lu baud, %d satellites in view)%s\n", gpsDiagText(), (unsigned long)gpsData.chars,
                  (unsigned long)gpsData.baud, gpsData.inView, gpsData.phone ? " - using phone GPS" : "");
  } else if (!strcmp(c, "GPSRAW")) { gpsRawEcho = !gpsRawEcho; Serial.printf("[GPS] raw output %s\n", gpsRawEcho ? "on" : "off"); }
  else if (*c) Serial.printf("[ERR] unknown command: %s\n", c);
}

static void handleSerial() {
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') {
      cmdBuf[cmdLen] = 0;
      if (cmdLen) handleCommand(cmdBuf);
      cmdLen = 0;
    } else if (cmdLen < sizeof(cmdBuf) - 1) cmdBuf[cmdLen++] = ch;
  }
}

static void printData() {
  const GpsData &g = gpsData;
  Serial.printf("[DATA] {\"valid\":%s,\"lat\":%.7f,\"lng\":%.7f,\"sats\":%d,\"in_view\":%d,\"chars\":%lu,"
                "\"speed_kmph\":%.1f,\"alt\":%.1f,\"course\":%.1f,\"hdop\":%.1f,\"nav\":%s,\"remaining\":%.0f}\n",
                g.fix ? "true" : "false", g.lat, g.lon, g.sats, g.inView, (unsigned long)g.chars,
                g.speedKmh, g.alt, g.courseOk ? g.course : -1.0f, g.hdop,
                route.loaded ? "true" : "false", route.loaded ? nav.remaining : 0.0f);
}

// ---------------------------------------------------------------- main
void setup() {
  Serial.begin(115200);
  pinMode(BUTTON_PIN, INPUT_PULLUP);
  uiBegin();                       // allocate the frame buffer before Wi-Fi takes RAM
  uiSplash("v" FW_VERSION, "Starting GPS...");
  appBegin();
  gpsBegin();
  uiSplash("v" FW_VERSION, "Starting Wi-Fi...");
  httpsBegin();
  netBegin();
  Serial.printf("[BOOT] Bike GPS v%s, free heap %u\n", FW_VERSION, (unsigned)ESP.getFreeHeap());
}

void loop() {
  static uint32_t lastFrame = 0, lastData = 0;
  uint32_t now = millis();

  if (gpsPoll()) appOnFix();
  appTick();
  netLoop();
  httpsLoop();
  overlandLoop();
  handleButton();
  handleSerial();

  if (now - lastData >= 1000) { lastData = now; printData(); }
  if (now - lastFrame >= 100) {
    lastFrame = now;
    uiRender();
    if (gpsPoll()) appOnFix(); // drain UART right after the (slow) frame push
  }
  static int8_t lastSource = -1;    // 0 = module, 1 = phone
  if (gpsData.fix && gpsData.phone != lastSource) {
    lastSource = gpsData.phone;
    appToast(gpsData.phone ? "Using phone GPS" : "Using GPS module", 0x2E8A, 2500);
    Serial.printf("[GPS] position from the %s\n", gpsData.phone ? "phone" : "module");
  }
  static GpsDiag lastDiag = GPS_FIXED;
  if (gpsData.diag != lastDiag) { lastDiag = gpsData.diag; Serial.printf("[GPS] %s\n", gpsDiagText()); }
  delay(1);
}
