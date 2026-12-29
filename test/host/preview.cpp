// Renders the round-display screens on a PC (no hardware) into PPM images.
// Build: see test/host/run_tests.sh
#include <LovyanGFX.hpp>
#include "app.h"
#include "gps.h"
#include "net.h"
#include "ui.h"
#include <cstdio>
#include <string>

// ---- globals normally provided by app.cpp / gps.cpp / net.cpp ----
Route route; Navigator nav; AppState app; TripStats trip; Trail trail;
GpsData gpsData; NetStatus netStatus;
static uint32_t fakeMs = 100000;
uint32_t millis() { return fakeMs; }
bool netPhoneActive() { return true; }
void appLocalTime(int &h, int &m) { int t = gpsData.hour * 60 + gpsData.minute + app.tzMin; t = ((t % 1440) + 1440) % 1440; h = t / 60; m = t % 60; }
void *uiHostSprite();

static void dump(const char *name) {
  uiRender();
  auto *fb = (LGFX_Sprite *)uiHostSprite();
  std::string path = std::string("/tmp/preview_") + name + ".ppm";
  FILE *f = fopen(path.c_str(), "wb");
  fprintf(f, "P6 240 240 255\n");
  for (int y = 0; y < 240; y++)
    for (int x = 0; x < 240; x++) {
      auto c = fb->readPixelRGB(x, y);
      unsigned char px[3] = {c.r, c.g, c.b};
      if ((x - 119.5f) * (x - 119.5f) + (y - 119.5f) * (y - 119.5f) > 120 * 120) px[0] = px[1] = px[2] = 0; // round glass
      fwrite(px, 1, 3, f);
    }
  fclose(f);
}

static int memRead(void *ctx, uint8_t *buf, int n) { return (int)fread(buf, 1, n, (FILE *)ctx); }

static void at(float d, float side, float speed) {
  int i = 0;
  while (i < route.np - 2 && route.cum[i + 1] < d) i++;
  float seg = route.cum[i + 1] - route.cum[i], t = (d - route.cum[i]) / seg;
  float dx = route.px[i + 1] - route.px[i], dy = route.py[i + 1] - route.py[i], L = sqrtf(dx * dx + dy * dy);
  double la, lo;
  route.unproject(route.px[i] + dx * t + (dy / L) * side, route.py[i] + dy * t - (dx / L) * side, la, lo);
  gpsData.fix = true; gpsData.lat = la; gpsData.lon = lo; gpsData.speedKmh = speed;
  gpsData.course = navBearingDeg(dx, dy); gpsData.courseOk = true;
  app.heading = gpsData.course; app.headingKnown = true;
  for (int k = 0; k < 5; k++) nav.update(route, la, lo);
  // breadcrumb trail along the travelled part
  trail.clear();
  for (float s = 0; s < d; s += 15) {
    int j = 0; while (j < route.np - 2 && route.cum[j + 1] < s) j++;
    float tt = (s - route.cum[j]) / (route.cum[j + 1] - route.cum[j]);
    double a, b; route.unproject(route.px[j] + (route.px[j + 1] - route.px[j]) * tt, route.py[j] + (route.py[j + 1] - route.py[j]) * tt, a, b);
    int k = trail.head; trail.lat[k] = a; trail.lon[k] = b; trail.head = (k + 1) % TRAIL_N; if (trail.count < TRAIL_N) trail.count++;
  }
}

int main() {
  uiBegin();
  FILE *f = fopen("test/host/sample_route.txt", "rb");
  if (!f || !route.load(memRead, f)) { printf("route load failed\n"); return 1; }
  fclose(f);
  gpsData.timeOk = true; gpsData.hour = 10; gpsData.minute = 15; gpsData.sats = 9; gpsData.inView = 11; gpsData.chars = 5000; gpsData.alt = 216;
  trip.distM = 12400; trip.movingS = 1860; trip.maxKmh = 63;
  netStatus.mode = NET_CONNECTED; strcpy(netStatus.ip, "192.168.43.27"); strcpy(netStatus.ssid, "Deepak's Phone");
  app.tzMin = 330; app.batteryPct = 94;

  app.view = VIEW_NAV; at(430, 2, 34); dump("1_nav_turn");
  at(860, 1, 22); dump("2_nav_roundabout");
  at(860, 75, 22); for (int k = 0; k < 5; k++) nav.update(route, gpsData.lat, gpsData.lon); dump("3_nav_offroute");
  at(1950, 0, 12); dump("4_nav_arrive");
  at(430, 2, 34);
  // every map theme (THEME_AUTO resolves to Day at 10:15)
  for (uint8_t t = 0; t < THEME_COUNT; t++) {
    char n[32]; snprintf(n, sizeof(n), "theme%u_nav", t);
    app.theme = t; app.view = VIEW_NAV; for (int k = 0; k < 25; k++) uiRender(); dump(n);  // let the zoom settle
    snprintf(n, sizeof(n), "theme%u_dash", t);
    app.view = VIEW_DASH; dump(n);
  }
  app.theme = THEME_NIGHT;
  app.view = VIEW_OVERVIEW; dump("5_overview");
  app.view = VIEW_DASH; dump("6_dash");
  app.view = VIEW_CONNECT; dump("7_connect");
  netStatus.mode = NET_SETUP_AP; strcpy(netStatus.apSsid, "BikeGPS-3F2A"); strcpy(netStatus.apPass, "9c41e07b"); strcpy(netStatus.message, "");
  dump("8_setup");
  netStatus.mode = NET_DIRECT; strcpy(netStatus.ip, "192.168.4.1"); netStatus.stations = 0; dump("8_direct_join");
  netStatus.stations = 1; dump("8_direct_open");
  netStatus.mode = NET_CONNECTED;
  route.clear(); nav.reset(); app.view = VIEW_NAV; dump("9_nav_nodest");
  strcpy(app.toast, "Route received"); app.toastColor = 0x2E8A; app.toastUntil = fakeMs + 1000; dump("10_toast");
  app.toastUntil = 0; app.holdMs = 3200; dump("11_hold");
  // phone GPS backup, and an unreadable module
  app.holdMs = 0; gpsData.phone = true; gpsData.acc = 8; dump("12_phone_gps");
  app.view = VIEW_DASH; dump("13_phone_dash");
  gpsData.phone = gpsData.fix = false; app.hasLast = false; gpsData.diag = GPS_GARBLED; app.view = VIEW_NAV; dump("14_bad_gps");
  printf("preview OK\n");
  return 0;
}
