#include "net.h"
#include "config.h"
#include "app.h"
#include "gps.h"
#include "https.h"
#include "overland.h"
#include "web_assets.h"
#include <WiFi.h>
#include <esp_netif.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <stdarg.h>
#include <stdlib.h>
#include <math.h>

NetStatus netStatus;

static WebServer server(80);
static DNSServer dns;
static Preferences wprefs;

static char savedSsid[MAX_SAVED_WIFI][33];
static char savedPass[MAX_SAVED_WIFI][65];

static uint8_t tryIndex = 0;
static uint32_t tryStart = 0;
static uint8_t tryCount = 0;          // failed attempts since the last connection
static uint32_t directScanAt = 0;     // last search for saved networks on the direct link
static bool directScanning = false;
static uint32_t directSwitchAt = 0;   // change to the direct link after the page got its answer
static bool paired = false;           // a phone has used the direct link before
static bool mdnsUp = false;
static uint32_t setupStart = 0;
static bool joinPending = false;      // trying new credentials while in setup
static uint32_t joinStart = 0;
static uint32_t joinedAt = 0;
static bool uploadOk = false;
static size_t uploadBytes = 0;
static File uploadFile;

static const IPAddress AP_IP(192, 168, 4, 1);

// ------------------------------------------------------------ JSON helper
struct JBuf {
  char *b; size_t cap; size_t len = 0;
  JBuf(char *buf, size_t c) : b(buf), cap(c) { b[0] = 0; }
  void add(const char *fmt, ...) {
    if (len >= cap - 1) return;
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(b + len, cap - len, fmt, ap);
    va_end(ap);
    if (n > 0) len = (len + n < cap - 1) ? len + n : cap - 1;
  }
  void str(const char *s) { // quoted + escaped
    add("\"");
    for (; *s && len < cap - 8; s++) {
      unsigned char c = (unsigned char)*s;
      if (c == '"' || c == '\\') { b[len++] = '\\'; b[len++] = c; }
      else if (c < 0x20) { len += snprintf(b + len, cap - len, "\\u%04x", c); }
      else b[len++] = c;
    }
    b[len] = 0;
    add("\"");
  }
};

static char jsonBuf[2048];

static void sendJson(int code, const char *body) {
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", body);
}

static void sendGz(const uint8_t *data, size_t len, const char *type) {
  server.sendHeader("Content-Encoding", "gzip");
  server.sendHeader("Cache-Control", "no-cache");
  server.setContentLength(len);
  server.send(200, type, "");
  // send in chunks so a slow phone connection doesn't stall the GPS loop for long
  size_t off = 0;
  while (off < len) {
    size_t n = len - off > 4096 ? 4096 : len - off;
    server.sendContent((const char *)data + off, n);
    off += n;
  }
}

// ------------------------------------------------------------ saved networks
static void loadSaved() {
  netStatus.savedCount = 0;
  for (int i = 0; i < MAX_SAVED_WIFI; i++) {
    char k[4] = {'s', (char)('0' + i), 0};
    char kp[4] = {'p', (char)('0' + i), 0};
    String s = wprefs.getString(k, "");
    String p = wprefs.getString(kp, "");
    if (s.length()) {
      snprintf(savedSsid[netStatus.savedCount], 33, "%s", s.c_str());
      snprintf(savedPass[netStatus.savedCount], 65, "%s", p.c_str());
      netStatus.savedCount++;
    }
  }
}

static void storeSaved() {
  for (int i = 0; i < MAX_SAVED_WIFI; i++) {
    char k[4] = {'s', (char)('0' + i), 0};
    char kp[4] = {'p', (char)('0' + i), 0};
    if (i < netStatus.savedCount) { wprefs.putString(k, savedSsid[i]); wprefs.putString(kp, savedPass[i]); }
    else { wprefs.remove(k); wprefs.remove(kp); }
  }
}

static void setMsg(const char *fmt, ...) {
  va_list ap; va_start(ap, fmt);
  vsnprintf(netStatus.message, sizeof(netStatus.message), fmt, ap);
  va_end(ap);
  Serial.printf("[WIFI] %s\n", netStatus.message);
}

bool netAddWifi(const char *ssid, const char *pass) {
  if (!ssid || !*ssid || strlen(ssid) > 32 || strlen(pass) > 64) return false;
  // remove existing entry with same name, then insert at the front (highest priority)
  int n = netStatus.savedCount;
  for (int i = 0; i < n; i++) {
    if (strcmp(savedSsid[i], ssid) == 0) {
      for (int j = i; j < n - 1; j++) { strcpy(savedSsid[j], savedSsid[j + 1]); strcpy(savedPass[j], savedPass[j + 1]); }
      n--; break;
    }
  }
  if (n >= MAX_SAVED_WIFI) n = MAX_SAVED_WIFI - 1;
  for (int j = n; j > 0; j--) { strcpy(savedSsid[j], savedSsid[j - 1]); strcpy(savedPass[j], savedPass[j - 1]); }
  snprintf(savedSsid[0], 33, "%s", ssid);
  snprintf(savedPass[0], 65, "%s", pass);
  netStatus.savedCount = n + 1;
  storeSaved();
  setMsg("Saved network %s", ssid);
  tryIndex = 0;
  if (netStatus.mode == NET_SETUP_AP) {
    // keep the hotspot up while we test the new credentials
    WiFi.disconnect(false);
    WiFi.begin(savedSsid[0], savedPass[0]);
    joinPending = true; joinStart = millis();
    snprintf(netStatus.ssid, sizeof(netStatus.ssid), "%s", ssid);
    setMsg("Trying %s ...", ssid);
  } else if (netStatus.mode == NET_CONNECTING) {
    tryStart = 0; tryCount = 0; // retry immediately with the new network first
  } // on the direct link: joined once the phone has left
  return true;
}

void netForgetAll() {
  netStatus.savedCount = 0;
  storeSaved();
  setMsg("All saved networks removed");
  WiFi.disconnect(false);
  netStartSetup();
}

static bool forgetOne(const char *ssid) {
  int n = netStatus.savedCount;
  for (int i = 0; i < n; i++) {
    if (strcmp(savedSsid[i], ssid) == 0) {
      for (int j = i; j < n - 1; j++) { strcpy(savedSsid[j], savedSsid[j + 1]); strcpy(savedPass[j], savedPass[j + 1]); }
      netStatus.savedCount--;
      storeSaved();
      setMsg("Removed %s", ssid);
      return true;
    }
  }
  return false;
}

bool netPhoneActive() { return netStatus.lastPhoneMs && millis() - netStatus.lastPhoneMs < 6000; }

void netPrintIp() {
  if (netStatus.mode == NET_CONNECTED) Serial.printf("[IP] http://%s/\n", netStatus.ip);
  else if (netStatus.mode == NET_DIRECT) Serial.printf("[WIFI] Direct link %s (password %s) -> https://%s/\n", netStatus.apSsid, netStatus.apPass, netStatus.ip);
  else if (netStatus.mode == NET_SETUP_AP) Serial.printf("[WIFI] Setup hotspot %s (password %s) -> http://192.168.4.1/\n", netStatus.apSsid, netStatus.apPass);
  else Serial.println("[WIFI] Not connected");
}

// ------------------------------------------------------------ modes
static void startMdns() {
  if (mdnsUp) return;
  if (MDNS.begin(HOSTNAME)) { MDNS.addService("http", "tcp", 80); mdnsUp = true; }
}
static void stopMdns() { if (mdnsUp) { MDNS.end(); mdnsUp = false; } }

// router = false: DHCP does not name a gateway. The phone then sees that this network does
// not lead to the internet and keeps using mobile data for maps and routes, while
// 192.168.4.1 stays reachable over Wi-Fi.
static void startAp(bool router) {
  WiFi.softAPConfig(AP_IP, router ? AP_IP : IPAddress(0, 0, 0, 0), IPAddress(255, 255, 255, 0));
  WiFi.softAP(netStatus.apSsid, netStatus.apPass);
  WiFi.setTxPower(WIFI_TX_POWER);
  esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  uint8_t offer = router ? 1 : 0;
  esp_netif_dhcps_stop(ap);           // options can only be changed while it is stopped
  esp_err_t e = esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_ROUTER_SOLICITATION_ADDRESS, &offer, sizeof(offer));
  if (e == ESP_OK) e = esp_netif_dhcps_start(ap); else esp_netif_dhcps_start(ap);
  if (e != ESP_OK) Serial.printf("[WIFI] DHCP setup failed: 0x%x\n", (unsigned)e);
}

void netStartDirect() {
  stopMdns();
  joinPending = false;
  directSwitchAt = 0;
  WiFi.disconnect(false);
  WiFi.mode(WIFI_AP);
  startAp(false);
  netStatus.mode = NET_DIRECT;
  netStatus.stations = 0;
  snprintf(netStatus.ip, sizeof(netStatus.ip), "%s", AP_IP.toString().c_str());
  snprintf(netStatus.ssid, sizeof(netStatus.ssid), "%s", netStatus.apSsid);
  directScanning = false;
  directScanAt = millis();
  startMdns();
  if (!paired) app.view = VIEW_CONNECT;  // first time: show the QR codes
  setMsg("Direct link %s ready", netStatus.apSsid);
  netPrintIp();
}

// Phone gone and a saved network in range: go back to it
static void leaveDirect(uint8_t index) {
  stopMdns();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_TX_POWER);
  netStatus.mode = NET_CONNECTING;
  netStatus.ip[0] = 0;
  tryIndex = index; tryStart = 0; tryCount = 0;
}

void netSetDirectAlways(bool on) {
  netStatus.directAlways = on;
  wprefs.putBool("direct", on);
  if (on && (netStatus.mode == NET_CONNECTED || netStatus.mode == NET_CONNECTING)) directSwitchAt = millis() + 1000;
  if (!on) directSwitchAt = 0;
}

static void directLoop(uint32_t now) {
  static uint32_t lastCheck = 0;
  if (now - lastCheck < 500) return;
  lastCheck = now;
  uint8_t n = WiFi.softAPgetStationNum();
  if (n != netStatus.stations) {
    bool joined = n > netStatus.stations;
    netStatus.stations = n;
    directScanAt = now;                  // short dropouts: give the phone time to come back
    appToast(joined ? "Phone connected" : "Phone disconnected", joined ? 0x2E8A : 0, 2500);
  }
  if (n && !paired && netPhoneActive()) { // the page is open: pairing is done
    paired = true;
    wprefs.putBool("paired", true);
    if (app.view == VIEW_CONNECT) app.view = VIEW_NAV;
  }

  if (directScanning) {
    int found = WiFi.scanComplete();
    if (found == WIFI_SCAN_RUNNING) return;
    directScanning = false;
    int match = -1;
    for (int k = 0; k < netStatus.savedCount && match < 0; k++)
      for (int i = 0; i < found; i++) if (WiFi.SSID(i) == savedSsid[k]) { match = k; break; }
    WiFi.scanDelete();
    if (match >= 0 && !n && !netStatus.directAlways) { leaveDirect(match); return; }
    WiFi.mode(WIFI_AP);                  // the search had switched the station side on
    directScanAt = now;
  } else if (!n && !netStatus.directAlways && netStatus.savedCount && now - directScanAt > DIRECT_SCAN_MS) {
    directScanning = true;
    WiFi.scanDelete();
    WiFi.scanNetworks(true);
  }
}

void netStartSetup() {
  stopMdns();
  joinPending = false;
  directSwitchAt = 0;
  WiFi.disconnect(false);
  WiFi.mode(WIFI_AP_STA);
  startAp(true);
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", AP_IP);
  netStatus.mode = NET_SETUP_AP;
  netStatus.ip[0] = 0;
  setupStart = millis();
  app.view = VIEW_CONNECT;
  setMsg("Setup hotspot %s started", netStatus.apSsid);
  WiFi.scanNetworks(true); // pre-scan so the page has a list quickly
}

static void leaveSetup() {
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setTxPower(WIFI_TX_POWER);
  joinPending = false;
  if (WiFi.status() == WL_CONNECTED) {
    netStatus.mode = NET_CONNECTED;
  } else {
    netStatus.mode = NET_CONNECTING;
    tryStart = 0; tryCount = 0;
  }
  if (app.view == VIEW_CONNECT) app.view = VIEW_NAV;
}

static void onConnected() {
  netStatus.mode = NET_CONNECTED;
  tryCount = 0;
  snprintf(netStatus.ip, sizeof(netStatus.ip), "%s", WiFi.localIP().toString().c_str());
  snprintf(netStatus.ssid, sizeof(netStatus.ssid), "%s", WiFi.SSID().c_str());
  startMdns();
  setMsg("Connected to %s", netStatus.ssid);
  netPrintIp();
  char t[48];
  snprintf(t, sizeof(t), "Wi-Fi %s", netStatus.ip);
  appToast(t, 0x2E8A, 4000);
}

// ------------------------------------------------------------ HTTP handlers
static bool isCaptiveRequest() {
  if (netStatus.mode != NET_SETUP_AP) return false;
  String host = server.hostHeader();
  return host.length() && host != AP_IP.toString() && host != String(HOSTNAME) + ".local";
}

static void redirectToPortal() {
  server.sendHeader("Location", String("http://") + AP_IP.toString() + "/", true);
  server.send(302, "text/plain", "");
}

static void handleRoot() {
  if (isCaptiveRequest()) { redirectToPortal(); return; }
  if (netStatus.mode == NET_SETUP_AP) sendGz(SETUP_HTML_GZ, SETUP_HTML_GZ_LEN, "text/html");
  else sendGz(INDEX_HTML_GZ, INDEX_HTML_GZ_LEN, "text/html");
}

static void buildStatus(JBuf &j) {
  const GpsData &g = gpsData;
  j.add("{\"fw\":\"%s\",\"up\":%lu,\"heap\":%u,", FW_VERSION, (unsigned long)(millis() / 1000), (unsigned)ESP.getFreeHeap());
  j.add("\"gps\":{\"fix\":%s,\"lat\":%.7f,\"lng\":%.7f,\"spd\":%.1f,\"crs\":%.1f,\"crsOk\":%s,\"alt\":%.0f,\"hdop\":%.1f,\"sats\":%d,\"view\":%d,\"chars\":%lu,\"baud\":%lu,\"hz\":%u,\"phone\":%s,\"bg\":%s,\"diag\":%u,\"acc\":%.0f",
        g.fix ? "true" : "false", g.lat, g.lon, g.speedKmh, app.heading, g.courseOk ? "true" : "false", g.alt, g.hdop, g.sats, g.inView,
        (unsigned long)g.chars, (unsigned long)g.baud, g.rateHz,
        g.phone ? "true" : "false", overlandActive() ? "true" : "false", (unsigned)g.diag, g.phone ? g.acc : 0.0f);
  if (g.timeOk) j.add(",\"utc\":\"%04d-%02d-%02dT%02d:%02d:%02dZ\"", g.year, g.month, g.day, g.hour, g.minute, g.second);
  j.add("},");
  if (app.hasLast) j.add("\"last\":[%.7f,%.7f],", app.lastLat, app.lastLon);
  j.add("\"nav\":{\"route\":%s", route.loaded ? "true" : "false");
  if (route.loaded) {
    j.add(",\"id\":%lu,\"dest\":", (unsigned long)route.id);
    j.str(route.destName);
    j.add(",\"dlat\":%.7f,\"dlng\":%.7f,\"total\":%.0f,\"profile\":", route.destLat, route.destLon, route.total);
    j.str(route.profile);
    j.add(",\"snap\":%s,\"rem\":%.0f,\"eta\":%.0f,\"prog\":%.0f,\"off\":%s,\"arr\":%s,\"dist\":%.0f",
          nav.snapped ? "true" : "false", nav.snapped ? nav.remaining : route.total, nav.etaSeconds(route), nav.progress,
          nav.offRoute ? "true" : "false", nav.arrived ? "true" : "false", nav.dist);
    if (nav.nextStep >= 0) {
      const NavStep &s = route.steps[nav.nextStep];
      j.add(",\"next\":{\"kind\":%u,\"ang\":%d,\"exit\":%u,\"dist\":%.0f,\"name\":", s.kind, s.angle, s.exitNo, nav.nextDist);
      j.str(s.name);
      j.add("}");
    }
  }
  j.add("},\"trip\":{\"dist\":%.0f,\"mov\":%lu,\"max\":%.1f},", trip.distM, (unsigned long)trip.movingS, trip.maxKmh);
  j.add("\"ui\":{\"view\":%u,\"zoom\":%u,\"theme\":%u,\"tz\":%d},\"bat\":%d,", app.view, app.zoom, app.theme, app.tzMin, app.batteryPct);
  j.add("\"net\":{\"https\":%s,\"mode\":%u,\"ssid\":", httpsReady() ? "true" : "false", netStatus.mode);
  j.str(netStatus.ssid);
  j.add(",\"ip\":\"%s\",\"rssi\":%d,\"msg\":", netStatus.ip, netStatus.mode == NET_CONNECTED ? (int)WiFi.RSSI() : 0);
  j.str(netStatus.message);
  j.add("}}");
}

static void handleStatus() {
  netStatus.lastPhoneMs = millis();
  JBuf j(jsonBuf, sizeof(jsonBuf));
  buildStatus(j);
  sendJson(200, jsonBuf);
}

static void handleRouteUpload() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    uploadOk = true; uploadBytes = 0;
    uploadFile = LittleFS.open(ROUTE_TMP, "w");
    if (!uploadFile) uploadOk = false;
  } else if (up.status == UPLOAD_FILE_WRITE) {
    uploadBytes += up.currentSize;
    if (uploadBytes > 300000) uploadOk = false; // sanity limit
    if (uploadOk && uploadFile.write(up.buf, up.currentSize) != up.currentSize) uploadOk = false;
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (uploadFile) uploadFile.close();
    if (up.status == UPLOAD_FILE_ABORTED) uploadOk = false;
  }
}

static void handleRouteDone() {
  netStatus.lastPhoneMs = millis();
  if (!uploadOk || uploadBytes == 0) {
    LittleFS.remove(ROUTE_TMP);
    sendJson(400, "{\"ok\":false,\"error\":\"upload failed (storage full or too large)\"}");
    return;
  }
  char err[48];
  uint32_t t0 = millis();
  if (appLoadRouteFile(ROUTE_TMP, err, sizeof(err))) {
    LittleFS.remove(ROUTE_FILE);
    LittleFS.rename(ROUTE_TMP, ROUTE_FILE);
    if (gpsData.fix) nav.update(route, gpsData.lat, gpsData.lon);
    app.view = VIEW_NAV;
    appToast("Route received", 0x2E8A, 2500);
    Serial.printf("[NAV] new route to '%s': %.1f km, %u pts, %u steps, %u road pts (%lu ms, heap %u)\n",
                  route.destName, route.total / 1000.0f, route.np, route.ns, route.nr,
                  (unsigned long)(millis() - t0), (unsigned)ESP.getFreeHeap());
    JBuf j(jsonBuf, sizeof(jsonBuf));
    j.add("{\"ok\":true,\"id\":%lu,\"points\":%u,\"steps\":%u,\"roads\":%u,\"ways\":%u,\"heap\":%u}",
          (unsigned long)route.id, route.np, route.ns, route.nr, route.nw, (unsigned)ESP.getFreeHeap());
    sendJson(200, jsonBuf);
  } else {
    LittleFS.remove(ROUTE_TMP);
    char err2[48];
    if (LittleFS.exists(ROUTE_FILE)) appLoadRouteFile(ROUTE_FILE, err2, sizeof(err2)); // keep the old route
    JBuf j(jsonBuf, sizeof(jsonBuf));
    j.add("{\"ok\":false,\"error\":");
    j.str(err);
    j.add("}");
    sendJson(400, jsonBuf);
  }
}

// The https page sends the route in small pieces (body = text), because the TLS
// buffer is small: off = position of this piece, last=1 = load the route.
static void handleRoutePart() {
  netStatus.lastPhoneMs = millis();
  size_t off = strtoul(server.arg("off").c_str(), nullptr, 10);
  const String &body = server.arg("plain");
  File f = LittleFS.open(ROUTE_TMP, off ? "a" : "w");
  // size() is only right for an existing file; after opening with "w" it is the old size
  bool ok = f && (!off || f.size() == off) && off + body.length() <= 300000 && f.write((const uint8_t *)body.c_str(), body.length()) == body.length();
  if (f) f.close();
  if (!ok) { LittleFS.remove(ROUTE_TMP); sendJson(400, "{\"ok\":false,\"error\":\"upload failed, try again\"}"); return; }
  if (!server.hasArg("last")) { sendJson(200, "{\"ok\":true}"); return; }
  uploadOk = true; uploadBytes = off + body.length();
  handleRouteDone();
}

static void handleRouteGet() {
  if (!route.loaded || !LittleFS.exists(ROUTE_FILE)) { server.send(404, "text/plain", "no route"); return; }
  File f = LittleFS.open(ROUTE_FILE, "r");
  server.sendHeader("Cache-Control", "no-store");
  server.streamFile(f, "text/plain");
  f.close();
}

static void handleRouteClear() {
  appClearRoute();
  appToast("Navigation ended", 0, 2000);
  sendJson(200, "{\"ok\":true}");
}

static void handleTrail() {
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");
  char b[40];
  server.sendContent("[");
  for (uint16_t i = 0; i < trail.count; i++) {
    double la, lo;
    trail.get(i, la, lo);
    int n = snprintf(b, sizeof(b), "%s[%.6f,%.6f]", i ? "," : "", la, lo);
    server.sendContent(b, n);
  }
  server.sendContent("]");
  server.sendContent("");
}

static void handleCmd() {
  bool save = false;
  if (server.hasArg("view")) { int v = server.arg("view").toInt(); if (v >= 0 && v < VIEW_COUNT) { app.view = v; save = true; } }
  if (server.hasArg("zoom")) { int z = server.arg("zoom").toInt(); if (z >= 0 && z < ZOOM_COUNT) { app.zoom = z; save = true; } }
  if (server.hasArg("theme")) { int t = server.arg("theme").toInt(); if (t >= 0 && t < THEME_COUNT) { app.theme = t; save = true; } }
  if (server.hasArg("tz")) { int tz = server.arg("tz").toInt(); if (tz >= -720 && tz <= 840) { app.tzMin = tz; save = true; } }
  if (server.hasArg("tripreset")) { appResetTrip(); appToast("Trip reset", 0, 2000); }
  if (server.hasArg("toast")) appToast(server.arg("toast").c_str(), 0, 3000);
  if (save) appSaveUi();
  sendJson(200, "{\"ok\":true}");
}

// ------------------------------------------------------------ phone GPS backup
// GET or POST: lat, lon, spd (m/s), dir (degrees), acc (m), alt (m), ts (unix s).
// Works with the GPSLogger app ("Log to custom URL"); empty values are allowed.
// src=map only sets the start position for planning a route.
static bool argFloat(const char *name, float &out) {
  String s = server.arg(name);
  s.trim();
  if (!s.length()) return false;
  char *end;
  out = strtof(s.c_str(), &end);
  return end != s.c_str() && isfinite(out);
}

static void handleGps() {
  String la = server.arg("lat"), lo = server.arg("lon");
  char *e1, *e2;
  double lat = strtod(la.c_str(), &e1), lon = strtod(lo.c_str(), &e2);
  if (e1 == la.c_str() || e2 == lo.c_str() || !(fabs(lat) <= 90.0) || !(fabs(lon) <= 180.0) || (lat == 0 && lon == 0)) {
    sendJson(400, "{\"ok\":false,\"error\":\"lat and lon are required\"}");
    return;
  }
  if (server.arg("src") == "map") {
    appSetPosition(lat, lon);
    sendJson(200, "{\"ok\":true,\"used\":true}");
    return;
  }
  float spd = -1, dir = -1, acc = 20, alt = 0;
  argFloat("spd", spd); argFloat("dir", dir); argFloat("acc", acc); argFloat("alt", alt);
  uint32_t ts = strtoul(server.arg("ts").c_str(), nullptr, 10);
  // always 200, or the logger app would queue the point and send it again
  bool used = gpsPhoneFix(lat, lon, spd, dir, acc, alt, ts);
  sendJson(200, used ? "{\"ok\":true,\"used\":true}" : "{\"ok\":true,\"used\":false}");
}

// ------------------------------------------------------------ Google Maps short links
// The phone page cannot expand https://maps.app.goo.gl/... links itself (browsers
// block reading cross-site redirects), so the device does it over the hotspot's
// internet and returns the full Google Maps URL; the page then reads lat,lng
// from it. Only Google short-link hosts are accepted (no open proxy).
static bool isGoogleShortLink(const String &u) {
  return u.startsWith("https://maps.app.goo.gl/") || u.startsWith("https://goo.gl/maps/") ||
         u.startsWith("http://maps.app.goo.gl/") || u.startsWith("http://goo.gl/maps/");
}

static void handleResolve() {
  netStatus.lastPhoneMs = millis();
  String url = server.arg("url");
  url.trim();
  if (!isGoogleShortLink(url) || url.length() > 200) { sendJson(400, "{\"ok\":false,\"error\":\"Not a Google Maps share link\"}"); return; }
  if (WiFi.status() != WL_CONNECTED) { sendJson(503, "{\"ok\":false,\"error\":\"Device is not online\"}"); return; }
  if (ESP.getMaxAllocHeap() < 38000) { sendJson(503, "{\"ok\":false,\"error\":\"Device memory low, end navigation and try again\"}"); return; }
  if (url.startsWith("http://")) url = "https://" + url.substring(7);

  String loc;
  int code = 0;
  for (int hop = 0; hop < 4; hop++) {       // goo.gl -> maps.app.goo.gl -> google.com/maps/...
    WiFiClientSecure cli;
    cli.setInsecure();                      // only reading a redirect address, no data is sent
    HTTPClient http;
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    http.setConnectTimeout(6000);
    http.setTimeout(6000);
    http.setUserAgent("curl/8.5.0");        // Google answers plain clients with a 302 instead of a JS page
    const char *keys[] = {"Location"};
    if (!http.begin(cli, url)) break;
    http.collectHeaders(keys, 1);
    code = http.GET();
    loc = http.header("Location");
    http.end();
    if (code < 300 || code >= 400 || !loc.length()) break;
    url = loc;
    if (!isGoogleShortLink(url)) break;     // reached the real Google Maps address
  }
  if (!loc.length() || isGoogleShortLink(url)) {
    JBuf j(jsonBuf, sizeof(jsonBuf));
    j.add("{\"ok\":false,\"error\":\"Could not open the link (HTTP %d)\"}", code);
    sendJson(502, jsonBuf);
    return;
  }
  JBuf j(jsonBuf, sizeof(jsonBuf));
  j.add("{\"ok\":true,\"url\":");
  j.str(url.c_str());
  j.add("}");
  sendJson(200, jsonBuf);
}

static void handleWifiGet() {
  JBuf j(jsonBuf, sizeof(jsonBuf));
  j.add("{\"mode\":%u,\"ssid\":", netStatus.mode);
  j.str(netStatus.ssid);
  j.add(",\"ip\":\"%s\",\"joining\":%s,\"connected\":%s,\"msg\":", netStatus.ip, joinPending ? "true" : "false",
        WiFi.status() == WL_CONNECTED ? "true" : "false");
  j.str(netStatus.message);
  j.add(",\"always\":%s,\"ap\":", netStatus.directAlways ? "true" : "false");
  j.str(netStatus.apSsid);
  if (WiFi.status() == WL_CONNECTED) j.add(",\"staIp\":\"%s\"", WiFi.localIP().toString().c_str());
  j.add(",\"saved\":[");
  for (int i = 0; i < netStatus.savedCount; i++) { if (i) j.add(","); j.str(savedSsid[i]); }
  j.add("]}");
  sendJson(200, jsonBuf);
}

static void handleWifiAdd() {
  String ssid = server.arg("ssid"), pass = server.arg("pass");
  ssid.trim();
  if (!ssid.length() || ssid.length() > 32) { sendJson(400, "{\"ok\":false,\"error\":\"Enter the network name\"}"); return; }
  if (pass.length() && (pass.length() < 8 || pass.length() > 64)) { sendJson(400, "{\"ok\":false,\"error\":\"Password must be 8-64 characters\"}"); return; }
  netAddWifi(ssid.c_str(), pass.c_str());
  sendJson(200, "{\"ok\":true}");
}

static void handleWifiDirect() {
  netSetDirectAlways(server.arg("always") == "1");
  sendJson(200, "{\"ok\":true}");
}

static void handleWifiForget() {
  if (server.hasArg("all")) { sendJson(200, "{\"ok\":true}"); delay(50); netForgetAll(); return; }
  bool ok = forgetOne(server.arg("ssid").c_str());
  sendJson(ok ? 200 : 404, ok ? "{\"ok\":true}" : "{\"ok\":false}");
}

static void handleScan() {
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED) { WiFi.scanNetworks(true); sendJson(200, "{\"scanning\":true}"); return; }
  if (n == WIFI_SCAN_RUNNING) { sendJson(200, "{\"scanning\":true}"); return; }
  JBuf j(jsonBuf, sizeof(jsonBuf));
  j.add("{\"scanning\":false,\"networks\":[");
  int shown = 0;
  for (int i = 0; i < n && shown < 20; i++) {
    String s = WiFi.SSID(i);
    if (!s.length()) continue;
    bool dup = false;
    for (int k = 0; k < i; k++) if (WiFi.SSID(k) == s) { dup = true; break; }
    if (dup) continue;
    if (shown++) j.add(",");
    j.add("{\"ssid\":");
    j.str(s.c_str());
    j.add(",\"rssi\":%d,\"open\":%s}", (int)WiFi.RSSI(i), WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "true" : "false");
  }
  j.add("]}");
  WiFi.scanDelete();
  if (server.hasArg("refresh")) WiFi.scanNetworks(true);
  sendJson(200, jsonBuf);
}

static void handleNotFound() {
  if (netStatus.mode == NET_SETUP_AP) { redirectToPortal(); return; }
  server.send(404, "text/plain", "Not found");
}

// ------------------------------------------------------------ public
void netBegin() {
  wprefs.begin("wifi", false);
  loadSaved();
  netStatus.directAlways = wprefs.getBool("direct", false);
  paired = wprefs.getBool("paired", false);

  uint64_t mac = ESP.getEfuseMac();
  uint32_t lo = (uint32_t)(mac >> 24);
  snprintf(netStatus.apSsid, sizeof(netStatus.apSsid), "%s%04X", AP_SSID_PREFIX, (unsigned)((mac >> 32) & 0xFFFF));
  // per-device hotspot password, shown on the round display
  uint32_t h = lo * 2654435761UL ^ 0x5bd1e995UL;
  snprintf(netStatus.apPass, sizeof(netStatus.apPass), "%08lx", (unsigned long)h);

  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  WiFi.mode(WIFI_STA);
  WiFi.setHostname(HOSTNAME);
  WiFi.setTxPower(WIFI_TX_POWER);
  WiFi.setSleep(true); // modem sleep: saves battery, still responsive

  server.on("/", HTTP_GET, handleRoot);
  server.on("/setup", HTTP_GET, []() { sendGz(SETUP_HTML_GZ, SETUP_HTML_GZ_LEN, "text/html"); });
  server.on("/api/status", HTTP_GET, handleStatus);
  server.on("/api/route", HTTP_POST, handleRouteDone, handleRouteUpload);
  server.on("/api/route/part", HTTP_POST, handleRoutePart);
  server.on("/api/route", HTTP_GET, handleRouteGet);
  server.on("/api/route/clear", HTTP_POST, handleRouteClear);
  server.on("/api/trail", HTTP_GET, handleTrail);
  server.on("/api/cmd", HTTP_POST, handleCmd);
  server.on("/api/gps", HTTP_GET, handleGps);
  server.on("/api/gps", HTTP_POST, handleGps);
  server.on("/api/wifi", HTTP_GET, handleWifiGet);
  server.on("/api/wifi", HTTP_POST, handleWifiAdd);
  server.on("/api/wifi/forget", HTTP_POST, handleWifiForget);
  server.on("/api/wifi/direct", HTTP_POST, handleWifiDirect);
  server.on("/api/scan", HTTP_GET, handleScan);
  server.on("/api/resolve", HTTP_GET, handleResolve);
  // captive-portal probes (Android, iOS, Windows)
  const char *probes[] = {"/generate_204", "/gen_204", "/hotspot-detect.html", "/library/test/success.html",
                          "/connecttest.txt", "/ncsi.txt", "/redirect", "/canonical.html", "/success.txt"};
  for (const char *p : probes) server.on(p, HTTP_GET, []() {
      if (netStatus.mode == NET_SETUP_AP) redirectToPortal();
      else server.send(204, "text/plain", "");
    });
  server.onNotFound(handleNotFound);
  server.begin();

  if (netStatus.savedCount == 0 || netStatus.directAlways) {
    netStartDirect();
  } else {
    netStatus.mode = NET_CONNECTING;
    tryIndex = 0; tryStart = 0;
  }
}

void netLoop() {
  server.handleClient();
  uint32_t now = millis();

  if (directSwitchAt && (int32_t)(now - directSwitchAt) >= 0) { netStartDirect(); return; }
  if (netStatus.mode == NET_DIRECT) { directLoop(now); return; }

  if (netStatus.mode == NET_SETUP_AP) {
    dns.processNextRequest();
    if (joinPending) {
      if (WiFi.status() == WL_CONNECTED) {
        if (!joinedAt) {
          joinedAt = now;
          snprintf(netStatus.ip, sizeof(netStatus.ip), "%s", WiFi.localIP().toString().c_str());
          setMsg("Connected to %s (%s)", netStatus.ssid, netStatus.ip);
        }
        if (now - joinedAt > 12000) { // give the setup page time to show the result
          joinedAt = 0;
          leaveSetup();
          onConnected();
          app.view = VIEW_CONNECT; // show the QR code with the app address
        }
      } else if (now - joinStart > 20000) {
        joinPending = false; joinedAt = 0;
        WiFi.disconnect(false);
        setMsg("Could not join %s. Check name/password and 2.4 GHz.", netStatus.ssid);
        appToast("Wi-Fi join failed", 0xF8A0, 4000);
      }
    } else if (now - setupStart > SETUP_AP_TIMEOUT_MS && WiFi.softAPgetStationNum() == 0) {
      setMsg("Setup timed out");
      leaveSetup();
    }
    return;
  }

  if (netStatus.mode == NET_CONNECTED) {
    if (WiFi.status() != WL_CONNECTED) {
      stopMdns();
      netStatus.mode = NET_CONNECTING;
      netStatus.ip[0] = 0;
      setMsg("Wi-Fi lost, reconnecting");
      tryStart = 0; tryCount = 0;
    }
    return;
  }

  if (netStatus.mode == NET_CONNECTING) {
    if (WiFi.status() == WL_CONNECTED) { onConnected(); return; }
    if (netStatus.savedCount == 0) { netStartDirect(); return; }
    wl_status_t st = WiFi.status();
    bool failedFast = (st == WL_NO_SSID_AVAIL || st == WL_CONNECT_FAILED) && now - tryStart > 4000;
    if (tryStart == 0 || now - tryStart > 12000 || failedFast) {
      if (tryStart != 0) {
        tryIndex = (tryIndex + 1) % netStatus.savedCount;
        if (++tryCount >= netStatus.savedCount) { netStartDirect(); return; }  // none here: away from home
      }
      if (tryIndex >= netStatus.savedCount) tryIndex = 0;
      snprintf(netStatus.ssid, sizeof(netStatus.ssid), "%s", savedSsid[tryIndex]);
      WiFi.disconnect(false);
      WiFi.begin(savedSsid[tryIndex], savedPass[tryIndex]);
      tryStart = now ? now : 1;
      setMsg("Trying %s", netStatus.ssid);
    }
  }
}
