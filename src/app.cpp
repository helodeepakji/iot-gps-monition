#include "app.h"
#include "config.h"
#include "gps.h"
#include "https.h"
#include <LittleFS.h>
#include <Preferences.h>

Route route;
Navigator nav;
AppState app;
TripStats trip;
Trail trail;

static Preferences prefs;
static double tripLastLat = 0, tripLastLon = 0;
static bool tripHasLast = false;
static uint32_t lastMoveTick = 0;
static uint32_t lastPersist = 0;
static bool wasArrived = false, wasOff = false;

void Trail::add(double la, double lo) {
  if (count) {
    uint16_t last = (head + TRAIL_N - 1) % TRAIL_N;
    if (navHaversine(lat[last], lon[last], la, lo) < 10.0) return;
  }
  lat[head] = (float)la; lon[head] = (float)lo;
  head = (head + 1) % TRAIL_N;
  if (count < TRAIL_N) count++;
}

static int fsRead(void *ctx, uint8_t *buf, int n) {
  File *f = (File *)ctx;
  return f->read(buf, n);
}

bool appLoadRouteFile(const char *path, char *errOut, size_t errLen) {
  File f = LittleFS.open(path, "r");
  if (!f) { snprintf(errOut, errLen, "file missing"); route.clear(); return false; }
  // Leave room for the https page (phone GPS). Once it runs, it already has its memory.
  route.reserveAreas = httpsActive() ? 20000 : 45000;
  bool ok = route.load(fsRead, &f);
  f.close();
  nav.reset();
  wasArrived = wasOff = false;
  if (!ok) snprintf(errOut, errLen, "%s", route.error());
  return ok;
}

void appClearRoute() {
  route.clear();
  nav.reset();
  LittleFS.remove(ROUTE_FILE);
  wasArrived = wasOff = false;
}

void appToast(const char *msg, uint16_t color, uint32_t ms) {
  snprintf(app.toast, sizeof(app.toast), "%s", msg);
  app.toastColor = color;
  app.toastUntil = millis() + ms;
}

void appSaveUi() {
  prefs.putUChar("view", app.view);
  prefs.putUChar("zoom", app.zoom);
  prefs.putUChar("theme", app.theme);
  prefs.putShort("tz", app.tzMin);
}

void appResetTrip() {
  trip = TripStats();
  tripHasLast = false;
  trail.clear();
  prefs.putFloat("tripD", 0);
  prefs.putUInt("tripT", 0);
  prefs.putFloat("tripM", 0);
}

static size_t heapBlock() { return (size_t)ESP.getMaxAllocHeap(); }

// Li-ion voltage -> percent (resting voltage, rough)
static int8_t batteryPercent(float v) {
  static const float V[] = {3.30f, 3.50f, 3.62f, 3.70f, 3.76f, 3.82f, 3.90f, 4.00f, 4.10f, 4.20f};
  static const float P[] = {0, 5, 15, 30, 45, 60, 72, 84, 94, 100};
  if (v <= V[0]) return 0;
  for (int i = 1; i < 10; i++)
    if (v < V[i]) return (int8_t)lroundf(P[i - 1] + (P[i] - P[i - 1]) * (v - V[i - 1]) / (V[i] - V[i - 1]));
  return 100;
}

void appBegin() {
  route.freeHeap = heapBlock;   // skip parks/buildings if they would starve Wi-Fi
  prefs.begin("bikegps", false);
  app.view = prefs.getUChar("view", VIEW_NAV);
  if (app.view >= VIEW_COUNT || app.view == VIEW_CONNECT) app.view = VIEW_NAV;
  app.zoom = prefs.getUChar("zoom", 0);
  if (app.zoom >= ZOOM_COUNT) app.zoom = 0;
  app.theme = prefs.getUChar("theme", THEME_NIGHT);
  if (app.theme >= THEME_COUNT) app.theme = THEME_NIGHT;
  app.tzMin = prefs.getShort("tz", 330);
  app.lastLat = prefs.getDouble("lat", 0);
  app.lastLon = prefs.getDouble("lon", 0);
  app.hasLast = app.lastLat != 0 || app.lastLon != 0;
  trip.distM = prefs.getFloat("tripD", 0);
  trip.movingS = prefs.getUInt("tripT", 0);
  trip.maxKmh = prefs.getFloat("tripM", 0);

  if (!LittleFS.begin(true)) {
    Serial.println("[FS] LittleFS mount failed");
    return;
  }
  if (LittleFS.exists(ROUTE_FILE)) {
    char err[48];
    if (appLoadRouteFile(ROUTE_FILE, err, sizeof(err)))
      Serial.printf("[NAV] resumed route to '%s' (%.1f km, %u pts, %u roads)\n", route.destName, route.total / 1000.0f, route.np, route.nr);
    else
      Serial.printf("[NAV] stored route unreadable: %s\n", err);
  }
}

void appLocalTime(int &h, int &m) {
  int mins = gpsData.hour * 60 + gpsData.minute + app.tzMin;
  mins = ((mins % 1440) + 1440) % 1440;
  h = mins / 60; m = mins % 60;
}

// Start position chosen by hand: enough to plan a route, but it does not move.
void appSetPosition(double lat, double lon) {
  app.lastLat = lat; app.lastLon = lon; app.hasLast = true;
  prefs.putDouble("lat", lat);
  prefs.putDouble("lon", lon);
  lastPersist = millis();
}

void appOnFix() {
  const GpsData &g = gpsData;
  app.lastLat = g.lat; app.lastLon = g.lon;
  if (!app.hasLast || millis() - lastPersist > 10UL * 60UL * 1000UL) {
    prefs.putDouble("lat", g.lat);
    prefs.putDouble("lon", g.lon);
    lastPersist = millis();
  }
  app.hasLast = true;

  // trip statistics (ignore jitter while standing still / poor fixes)
  if (g.speedKmh > 3.0f && g.hdop < 5.0f) {
    if (tripHasLast) {
      double d = navHaversine(tripLastLat, tripLastLon, g.lat, g.lon);
      if (d > 4.0 && d < 200.0) { trip.distM += d; tripLastLat = g.lat; tripLastLon = g.lon; }
      else if (d >= 200.0) { tripLastLat = g.lat; tripLastLon = g.lon; }
    } else { tripLastLat = g.lat; tripLastLon = g.lon; tripHasLast = true; }
    if (g.speedKmh > trip.maxKmh && g.speedKmh < 250) trip.maxKmh = g.speedKmh;
  }
  trail.add(g.lat, g.lon);

  if (route.loaded) {
    nav.update(route, g.lat, g.lon);
    if (nav.arrived && !wasArrived) appToast("You have arrived!", 0x2E8A, 6000);
    if (nav.offRoute && !wasOff && !nav.arrived) appToast("Off route", 0xFC60, 3000);
    wasArrived = nav.arrived;
    wasOff = nav.offRoute;
  }
}

static float angleDiff(float a, float b) { // shortest signed a - b
  float d = fmodf(a - b + 540.0f, 360.0f) - 180.0f;
  return d;
}

void appTick() {
  uint32_t now = millis();
#if BATTERY_PIN >= 0
  static uint32_t lastBat = 0;
  static float vBat = 0;
  if (now - lastBat >= 2000 || !lastBat) {
    lastBat = now ? now : 1;
    float v = analogReadMilliVolts(BATTERY_PIN) * BATTERY_DIVIDER / 1000.0f;
    vBat = vBat == 0 ? v : vBat + (v - vBat) * 0.2f;
    app.batteryPct = vBat > 2.5f ? batteryPercent(vBat) : -1;   // nothing connected -> hide
  }
#endif
  // moving time, once per second
  if (now - lastMoveTick >= 1000) {
    lastMoveTick = now;
    if (gpsData.fix && gpsData.speedKmh > 3.0f) {
      trip.movingS++;
      if (trip.movingS % 60 == 0) { // persist each minute of riding
        prefs.putFloat("tripD", trip.distM);
        prefs.putUInt("tripT", trip.movingS);
        prefs.putFloat("tripM", trip.maxKmh);
      }
    }
  }

  // display heading (updated at 10 Hz): GPS course when moving, else route direction
  static uint32_t lastHeadingTick = 0;
  if (now - lastHeadingTick < 100) return;
  lastHeadingTick = now;
  float target = app.heading;
  bool have = false;
  if (gpsData.courseOk) { target = gpsData.course; have = true; }
  else if (!app.headingKnown && route.loaded && nav.snapped && !nav.offRoute) { target = nav.routeBearing; have = true; }
  if (have) {
    if (!app.headingKnown) { app.heading = target; app.headingKnown = true; }
    else app.heading = fmodf(app.heading + angleDiff(target, app.heading) * 0.35f + 360.0f, 360.0f);
  }
}
