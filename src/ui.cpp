#include "ui.h"
#ifdef HOST_PREVIEW
#include <LovyanGFX.hpp>   // PC preview build (test/host/preview.cpp): sprite only
#include "config.h"
#else
#include "display.h"
#endif
#include "app.h"
#include "gps.h"
#include "net.h"
#include <math.h>

#ifdef HOST_PREVIEW
static LGFX_Sprite fb;
void *uiHostSprite() { return &fb; }
#else
static LGFX lcd;
static LGFX_Sprite fb(&lcd);
#endif

// ---------------------------------------------------------------- colours (RGB565)
static constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
static const uint16_t C_BG       = rgb(14, 18, 26);
static const uint16_t C_ROAD0    = rgb(92, 102, 120);
static const uint16_t C_ROAD1    = rgb(68, 78, 96);
static const uint16_t C_ROAD2    = rgb(46, 54, 68);
static const uint16_t C_ROUTE    = rgb(56, 150, 255);
static const uint16_t C_ROUTE_OL = rgb(16, 52, 120);
static const uint16_t C_DONE     = rgb(70, 82, 110);
static const uint16_t C_TRAIL    = rgb(40, 120, 140);
static const uint16_t C_WHITE    = rgb(245, 248, 252);
static const uint16_t C_GRAY     = rgb(150, 162, 180);
static const uint16_t C_DIM      = rgb(90, 100, 116);
static const uint16_t C_PANEL    = rgb(20, 26, 36);
static const uint16_t C_PANEL_BR = rgb(44, 54, 70);
static const uint16_t C_GREEN    = rgb(26, 140, 80);
static const uint16_t C_AMBER    = rgb(220, 140, 30);
static const uint16_t C_ORANGE   = rgb(240, 110, 30);
static const uint16_t C_RED      = rgb(230, 70, 70);
static const uint16_t C_BLUE     = rgb(35, 115, 245);
static const uint16_t C_DEST     = rgb(235, 72, 77);
static const uint16_t C_SLATE    = rgb(52, 62, 80);

// ---------------------------------------------------------------- small helpers
static void fmtDist(float m, char *out, size_t n) {
  if (m < 0) m = 0;
  if (m < 1000) snprintf(out, n, "%d m", m < 100 ? (int)(lroundf(m / 5) * 5) : (int)(lroundf(m / 10) * 10));
  else if (m < 10000) snprintf(out, n, "%.1f km", m / 1000.0f);
  else snprintf(out, n, "%d km", (int)lroundf(m / 1000.0f));
}

static void fmtEta(float sec, char *out, size_t n) {
  if (gpsData.timeOk) {
    int h, m;
    appLocalTime(h, m);
    int t = h * 60 + m + (int)lroundf(sec / 60.0f);
    t %= 1440;
    snprintf(out, n, "%02d:%02d", t / 60, t % 60);
  } else {
    int mins = (int)lroundf(sec / 60.0f);
    if (mins < 60) snprintf(out, n, "%d min", mins < 1 ? 1 : mins);
    else snprintf(out, n, "%dh%02d", mins / 60, mins % 60);
  }
}

// Draw text, shortening it with ".." so it fits maxW pixels.
static void drawFit(const char *s, int x, int y, int maxW) {
  char buf[48];
  snprintf(buf, sizeof(buf), "%s", s);
  if (fb.textWidth(buf) > maxW) {
    size_t L = strlen(buf);
    while (L > 1) {
      buf[--L] = 0;
      char t[52];
      snprintf(t, sizeof(t), "%s..", buf);
      if (fb.textWidth(t) <= maxW) { fb.drawString(t, x, y); return; }
    }
  }
  fb.drawString(buf, x, y);
}

struct Proj {
  double lat0, lon0, kx, ky;
  void set(double la, double lo) {
    lat0 = la; lon0 = lo; ky = NAV_M_PER_DEG_LAT; kx = NAV_M_PER_DEG_LON * cos(la * M_PI / 180.0);
  }
  void p(double la, double lo, float &x, float &y) const { x = (float)((lo - lon0) * kx); y = (float)((la - lat0) * ky); }
};

// world (metres) -> screen transform, optional rotation (heading-up)
struct Xf {
  float cx, cy, s, c, sn, ox, oy;
  void set(float scx, float scy, float scale, float headingDeg, float wx, float wy) {
    cx = scx; cy = scy; s = scale; ox = wx; oy = wy;
    float h = headingDeg * (float)M_PI / 180.0f;
    c = cosf(h); sn = sinf(h);
  }
  inline void to(float wx, float wy, float &x, float &y) const {
    float dx = wx - ox, dy = wy - oy;
    x = cx + (dx * c - dy * sn) * s;
    y = cy - (dx * sn + dy * c) * s;
  }
};

static inline bool segVisible(float x0, float y0, float x1, float y1) {
  const float lo = -20, hi = 260;
  if (x0 < lo && x1 < lo) return false;
  if (x0 > hi && x1 > hi) return false;
  if (y0 < lo && y1 < lo) return false;
  if (y0 > hi && y1 > hi) return false;
  return true;
}

static inline void seg(float x0, float y0, float x1, float y1, float r, uint16_t col) {
  if (!segVisible(x0, y0, x1, y1)) return;
  if (r < 0.9f) fb.drawLine((int)lroundf(x0), (int)lroundf(y0), (int)lroundf(x1), (int)lroundf(y1), col);
  else fb.drawWideLine((int)lroundf(x0), (int)lroundf(y0), (int)lroundf(x1), (int)lroundf(y1), r, col);
}

// ---------------------------------------------------------------- map layers
static void drawRoads(const Xf &xf, float worldR, bool thin) {
  if (!route.nw) return;
  // view box in road units (2 m)
  int16_t vx0 = (int16_t)constrain((xf.ox - worldR) / 2, -32767, 32767);
  int16_t vx1 = (int16_t)constrain((xf.ox + worldR) / 2, -32767, 32767);
  int16_t vy0 = (int16_t)constrain((xf.oy - worldR) / 2, -32767, 32767);
  int16_t vy1 = (int16_t)constrain((xf.oy + worldR) / 2, -32767, 32767);
  float roadW[3] = {7.0f, 5.0f, 3.5f}; // half-widths in metres
  uint16_t cols[3] = {C_ROAD0, C_ROAD1, C_ROAD2};
  // minor roads first, major on top
  for (int cls = 2; cls >= 0; cls--) {
    float r = thin ? 0 : roadW[cls] * xf.s;
    if (r > 5) r = 5;
    if (!thin && r < 0.9f && cls == 0) r = 1.0f;
    for (uint16_t w = 0; w < route.nw; w++) {
      const RoadWay &rw = route.ways[w];
      if (rw.cls != cls) continue;
      if (rw.maxx < vx0 || rw.minx > vx1 || rw.maxy < vy0 || rw.miny > vy1) continue;
      float px0, py0;
      xf.to(route.rx[rw.start] * 2.0f, route.ry[rw.start] * 2.0f, px0, py0);
      for (uint8_t k = 1; k < rw.len; k++) {
        float px1, py1;
        xf.to(route.rx[rw.start + k] * 2.0f, route.ry[rw.start + k] * 2.0f, px1, py1);
        seg(px0, py0, px1, py1, r, cols[cls]);
        px0 = px1; py0 = py1;
      }
    }
  }
}

static void drawRoute(const Xf &xf, float rMain, bool splitAtRider) {
  if (!route.loaded) return;
  int split = (splitAtRider && nav.snapped) ? nav.idx : -1;
  float sx, sy;
  // traveled part (dim)
  if (split >= 0) {
    float x0, y0;
    xf.to(route.px[0], route.py[0], x0, y0);
    for (int i = 1; i <= split; i++) {
      float x1, y1;
      xf.to(route.px[i], route.py[i], x1, y1);
      seg(x0, y0, x1, y1, rMain * 0.7f, C_DONE);
      x0 = x1; y0 = y1;
    }
    xf.to(nav.sx, nav.sy, sx, sy);
    seg(x0, y0, sx, sy, rMain * 0.7f, C_DONE);
  }
  // remaining part: outline pass then main colour pass
  for (int pass = 0; pass < 2; pass++) {
    float r = pass == 0 ? rMain + 1.8f : rMain;
    uint16_t col = pass == 0 ? C_ROUTE_OL : C_ROUTE;
    float x0, y0;
    int start;
    if (split >= 0) { xf.to(nav.sx, nav.sy, x0, y0); start = split + 1; }
    else { xf.to(route.px[0], route.py[0], x0, y0); start = 1; }
    for (int i = start; i < route.np; i++) {
      float x1, y1;
      xf.to(route.px[i], route.py[i], x1, y1);
      seg(x0, y0, x1, y1, r, col);
      x0 = x1; y0 = y1;
    }
  }
}

static void drawTrail(const Xf &xf, const Proj &pj) {
  if (trail.count < 2) return;
  float x0 = 0, y0 = 0;
  for (uint16_t i = 0; i < trail.count; i++) {
    double la, lo;
    trail.get(i, la, lo);
    float wx, wy, x1, y1;
    pj.p(la, lo, wx, wy);
    xf.to(wx, wy, x1, y1);
    if (i) seg(x0, y0, x1, y1, 1.2f, C_TRAIL);
    x0 = x1; y0 = y1;
  }
}

static void drawDestPin(float x, float y) {
  if (x < -10 || x > 250 || y < -10 || y > 250) return;
  fb.fillSmoothCircle((int)x, (int)y - 12, 8, C_WHITE);
  fb.fillTriangle((int)x - 6, (int)y - 8, (int)x + 6, (int)y - 8, (int)x, (int)y + 1, C_WHITE);
  fb.fillSmoothCircle((int)x, (int)y - 12, 6, C_DEST);
  fb.fillTriangle((int)x - 4, (int)y - 9, (int)x + 4, (int)y - 9, (int)x, (int)y - 1, C_DEST);
  fb.fillCircle((int)x, (int)y - 12, 2, C_WHITE);
}

// Rider marker: arrow pointing at angle (degrees, 0 = screen up)
static void drawRider(float cx, float cy, float angleDeg, float size, bool moving) {
  if (!moving) {
    fb.fillSmoothCircle((int)cx, (int)cy, (int)(size * 0.75f), C_WHITE);
    fb.fillSmoothCircle((int)cx, (int)cy, (int)(size * 0.55f), C_BLUE);
    return;
  }
  float a = angleDeg * (float)M_PI / 180.0f, c = cosf(a), s = sinf(a);
  auto P = [&](float x, float y, int &ox, int &oy) { // x right, y up (local)
    ox = (int)lroundf(cx + x * c + y * s);
    oy = (int)lroundf(cy + x * s - y * c);
  };
  int x1, y1, x2, y2, x3, y3, x4, y4;
  float k = size / 14.0f;
  P(0, 16 * k, x1, y1); P(-12 * k, -11 * k, x2, y2); P(0, -6 * k, x3, y3); P(12 * k, -11 * k, x4, y4);
  fb.fillTriangle(x1, y1, x2, y2, x3, y3, C_WHITE);
  fb.fillTriangle(x1, y1, x4, y4, x3, y3, C_WHITE);
  P(0, 11 * k, x1, y1); P(-8 * k, -7 * k, x2, y2); P(0, -3 * k, x3, y3); P(8 * k, -7 * k, x4, y4);
  fb.fillTriangle(x1, y1, x2, y2, x3, y3, C_BLUE);
  fb.fillTriangle(x1, y1, x4, y4, x3, y3, C_BLUE);
}

// Turn icon inside a ~36 px box centred at (cx, cy)
static void drawTurnIcon(int cx, int cy, uint8_t kind, int angle, uint8_t exitNo, uint16_t col) {
  const float W = 3.2f;
  if (kind == STEP_ARRIVE) { // flag
    fb.drawWideLine(cx - 8, cy + 16, cx - 8, cy - 14, 2.0f, col);
    for (int r = 0; r < 3; r++)
      for (int q = 0; q < 4; q++)
        if ((r + q) % 2 == 0) fb.fillRect(cx - 7 + q * 5, cy - 14 + r * 5, 5, 5, col);
    fb.drawRect(cx - 7, cy - 14, 20, 15, col);
    return;
  }
  if (kind == STEP_ROUNDABOUT) {
    fb.drawWideLine(cx, cy + 17, cx, cy + 9, W, col);
    fb.fillArc(cx, cy, 6, 9, 0, 360, col);
    float a = (angle - 90) * (float)M_PI / 180.0f;
    int ex = cx + (int)lroundf(cosf(a) * 17), ey = cy + (int)lroundf(sinf(a) * 17);
    int sx = cx + (int)lroundf(cosf(a) * 8), sy = cy + (int)lroundf(sinf(a) * 8);
    fb.drawWideLine(sx, sy, ex, ey, W, col);
    float ha = atan2f((float)(ey - sy), (float)(ex - sx));
    fb.fillTriangle(ex + (int)(cosf(ha) * 6), ey + (int)(sinf(ha) * 6),
                    ex + (int)(cosf(ha + 2.2f) * 7), ey + (int)(sinf(ha + 2.2f) * 7),
                    ex + (int)(cosf(ha - 2.2f) * 7), ey + (int)(sinf(ha - 2.2f) * 7), col);
    if (exitNo) {
      char b[4];
      snprintf(b, sizeof(b), "%u", exitNo);
      fb.setFont(&fonts::DejaVu9);
      fb.setTextDatum(middle_center);
      fb.setTextColor(col);
      fb.drawString(b, cx, cy + 1);
    }
    return;
  }
  if (abs(angle) >= 165) { // U-turn (direction follows the sign)
    int d = angle >= 0 ? 1 : -1;
    fb.drawWideLine(cx - 7 * d, cy + 16, cx - 7 * d, cy - 4, W, col);
    fb.fillArc(cx, cy - 4, 4, 10, 180, 360, col);
    fb.drawWideLine(cx + 7 * d, cy - 4, cx + 7 * d, cy + 4, W, col);
    fb.fillTriangle(cx + 7 * d - 7, cy + 4, cx + 7 * d + 7, cy + 4, cx + 7 * d, cy + 13, col);
    return;
  }
  // generic turn: stem up, then bend by angle with arrow head
  float a = angle * (float)M_PI / 180.0f;
  int jx = cx, jy = cy + 2;
  int stemTop = (kind == STEP_DEPART || abs(angle) < 12) ? cy - 8 : jy;
  fb.drawWideLine(cx, cy + 17, cx, stemTop, W, col);
  if (kind == STEP_DEPART || abs(angle) < 12) {
    fb.fillTriangle(cx - 9, cy - 6, cx + 9, cy - 6, cx, cy - 17, col);
    return;
  }
  float len = 12;
  int ex = jx + (int)lroundf(sinf(a) * len), ey = jy - (int)lroundf(cosf(a) * len);
  fb.drawWideLine(jx, jy, ex, ey, W, col);
  float hx = sinf(a), hy = -cosf(a);      // direction
  float nx = -hy, ny = hx;                // normal
  fb.fillTriangle((int)lroundf(ex + hx * 9), (int)lroundf(ey + hy * 9),
                  (int)lroundf(ex + nx * 7.5f), (int)lroundf(ey + ny * 7.5f),
                  (int)lroundf(ex - nx * 7.5f), (int)lroundf(ey - ny * 7.5f), col);
}

static void drawStatusDots() {
  uint16_t g = gpsData.fix ? rgb(40, 210, 120) : (gpsData.chars > 0 ? C_AMBER : C_RED);
  fb.fillSmoothCircle(22, 160, 4, g);
  uint16_t w = netStatus.mode == NET_CONNECTED ? rgb(40, 210, 120) : (netStatus.mode == NET_SETUP_AP ? C_BLUE : C_DIM);
  fb.fillSmoothCircle(218, 160, 4, w);
  if (netPhoneActive()) fb.drawCircle(218, 160, 6, w);
}

static void drawNorth(float headingDeg) {
  float a = -headingDeg * (float)M_PI / 180.0f;
  int x = 120 + (int)lroundf(sinf(a) * 106), y = 120 - (int)lroundf(cosf(a) * 106);
  fb.fillSmoothCircle(x, y, 8, C_PANEL);
  fb.setFont(&fonts::DejaVu9);
  fb.setTextDatum(middle_center);
  fb.setTextColor(C_RED);
  fb.drawString("N", x, y + 1);
}

static void bottomPill(const char *leftVal, const char *leftLbl, const char *center, const char *centerLbl,
                       const char *rightVal, const char *rightLbl) {
  fb.fillSmoothRoundRect(40, 178, 160, 42, 21, C_PANEL);
  fb.drawRoundRect(40, 178, 160, 42, 21, C_PANEL_BR);
  fb.setTextDatum(middle_center);
  fb.setFont(&fonts::DejaVu24);
  fb.setTextColor(C_WHITE);
  fb.drawString(center, 120, 193);
  fb.setFont(&fonts::DejaVu9);
  fb.setTextColor(C_GRAY);
  fb.drawString(centerLbl, 120, 211);
  fb.setFont(&fonts::DejaVu12);
  fb.setTextColor(C_WHITE);
  fb.drawString(leftVal, 76, 193);
  fb.drawString(rightVal, 164, 193);
  fb.setFont(&fonts::DejaVu9);
  fb.setTextColor(C_GRAY);
  fb.drawString(leftLbl, 76, 207);
  fb.drawString(rightLbl, 164, 207);
}

static void banner(uint16_t col, const char *line1, const char *line2) {
  fb.fillSmoothRoundRect(34, 22, 172, 58, 18, col);
  fb.setTextDatum(middle_center);
  fb.setFont(&fonts::DejaVu18);
  fb.setTextColor(C_WHITE);
  drawFit(line1, 120, 42, 150);
  if (line2 && *line2) {
    fb.setFont(&fonts::DejaVu12);
    drawFit(line2, 120, 66, 150);
  }
}

static float speedZoomMeters() {
  if (app.zoom > 0) return ZOOM_LEVELS[app.zoom];
  float v = gpsData.speedKmh;
  float R = v < 25 ? 160 : v < 50 ? 300 : 500;
  if (route.loaded && nav.snapped && !nav.offRoute && nav.nextStep >= 0 && nav.nextDist < 250 && R > 150) R = 150;
  return R;
}

// ---------------------------------------------------------------- views
static void viewNav() {
  fb.fillScreen(C_BG);
  bool havePos = gpsData.fix || app.hasLast;
  double lat = gpsData.fix ? gpsData.lat : app.lastLat;
  double lon = gpsData.fix ? gpsData.lon : app.lastLon;

  Proj pj;
  if (route.loaded) pj.set(route.lat0, route.lon0);
  else pj.set(lat, lon);

  float heading = app.headingKnown ? app.heading : 0;
  static float curR = 160;
  float R = speedZoomMeters();
  curR += (R - curR) * 0.25f;
  float scale = 125.0f / curR;

  if (havePos) {
    float wx, wy;
    pj.p(lat, lon, wx, wy);
    bool onRoute = route.loaded && nav.snapped && !nav.offRoute && nav.dist < 20;
    if (onRoute) { wx = nav.sx; wy = nav.sy; } // keep the marker glued to the road
    Xf xf;
    xf.set(120, 150, scale, heading, wx, wy);
    float worldR = 170.0f / scale;
    drawRoads(xf, worldR, false);
    drawTrail(xf, pj);
    float rr = constrain(6.0f * scale, 3.0f, 5.5f);
    drawRoute(xf, rr, true);
    if (route.loaded) {
      float dx, dy, tx, ty;
      xf.to(route.px[route.np - 1], route.py[route.np - 1], dx, dy);
      drawDestPin(dx, dy);
      if (nav.offRoute && nav.snapped) { // dashed line back to the route
        xf.to(nav.sx, nav.sy, tx, ty);
        float L = hypotf(tx - 120, ty - 150);
        int n = (int)(L / 8);
        for (int i = 0; i < n; i += 2) {
          float a0 = (float)i / n, a1 = (float)(i + 1) / n;
          seg(120 + (tx - 120) * a0, 150 + (ty - 150) * a0, 120 + (tx - 120) * a1, 150 + (ty - 150) * a1, 1.5f, C_ORANGE);
        }
      }
    }
    if (app.headingKnown) drawNorth(heading);
    drawRider(120, 150, 0, 14, app.headingKnown);
  }
  drawStatusDots();

  char a[24], b[48];
  // ---- top banner ----
  if (!gpsData.fix && !havePos) {
    snprintf(b, sizeof(b), gpsData.chars ? "%d satellites in view" : "No data from GPS", gpsData.inView);
    banner(C_SLATE, "Finding GPS...", b);
  } else if (route.loaded && nav.arrived) {
    banner(C_GREEN, "Arrived", route.destName);
  } else if (route.loaded && nav.offRoute) {
    banner(C_ORANGE, "Off route", netPhoneActive() ? "Rerouting..." : "Follow dashed line");
  } else if (route.loaded && nav.snapped) {
    fb.fillSmoothRoundRect(34, 22, 172, 58, 18, C_GREEN);
    int kind = STEP_ARRIVE, ang = 0, ex = 0;
    const char *name = route.destName;
    if (nav.nextStep >= 0) {
      const NavStep &s = route.steps[nav.nextStep];
      kind = s.kind; ang = s.angle; ex = s.exitNo; name = s.name;
    }
    drawTurnIcon(66, 43, kind, ang, ex, C_WHITE);
    fmtDist(nav.nextDist, a, sizeof(a));
    fb.setFont(&fonts::DejaVu24);
    fb.setTextDatum(middle_left);
    fb.setTextColor(C_WHITE);
    drawFit(a, 92, 43, 106);
    fb.setFont(&fonts::DejaVu12);
    fb.setTextDatum(middle_center);
    if (kind == STEP_ROUNDABOUT && !*name) { snprintf(b, sizeof(b), "Take exit %d", ex); name = b; }
    drawFit(*name ? name : (kind == STEP_ARRIVE ? "Destination" : "Continue"), 120, 68, 150);
  } else if (route.loaded) {
    banner(C_SLATE, gpsData.fix ? "Locating..." : "Waiting for GPS", route.destName);
  } else {
    if (netStatus.mode == NET_CONNECTED) snprintf(b, sizeof(b), "Open %s", netStatus.ip);
    else if (netStatus.mode == NET_SETUP_AP) snprintf(b, sizeof(b), "Wi-Fi setup: press button");
    else snprintf(b, sizeof(b), "Turn on phone hotspot");
    banner(C_SLATE, "No destination", b);
  }

  // ---- bottom pill ----
  char sp[8], lv[16], rv[16];
  snprintf(sp, sizeof(sp), "%d", (int)lroundf(gpsData.speedKmh));
  if (route.loaded && nav.snapped && !nav.arrived) {
    fmtDist(nav.remaining, lv, sizeof(lv));
    fmtEta(nav.etaSeconds(route), rv, sizeof(rv));
    bottomPill(lv, "LEFT", sp, "km/h", rv, gpsData.timeOk ? "ARRIVE" : "ETA");
  } else {
    fmtDist(trip.distM, lv, sizeof(lv));
    if (gpsData.timeOk) { int h, m; appLocalTime(h, m); snprintf(rv, sizeof(rv), "%02d:%02d", h, m); }
    else snprintf(rv, sizeof(rv), "--:--");
    bottomPill(lv, "TRIP", sp, "km/h", rv, "TIME");
  }
}

static void viewOverview() {
  fb.fillScreen(C_BG);
  bool havePos = gpsData.fix || app.hasLast;
  double lat = gpsData.fix ? gpsData.lat : app.lastLat;
  double lon = gpsData.fix ? gpsData.lon : app.lastLon;
  char a[24], b[24];

  Proj pj;
  float minx, miny, maxx, maxy, rx = 0, ry = 0;
  if (route.loaded) {
    pj.set(route.lat0, route.lon0);
    minx = route.minx; maxx = route.maxx; miny = route.miny; maxy = route.maxy;
  } else if (havePos && trail.count > 1) {
    pj.set(lat, lon);
    minx = maxx = miny = maxy = 0;
    for (uint16_t i = 0; i < trail.count; i++) {
      double la, lo; float x, y;
      trail.get(i, la, lo);
      pj.p(la, lo, x, y);
      minx = min(minx, x); maxx = max(maxx, x); miny = min(miny, y); maxy = max(maxy, y);
    }
  } else {
    fb.setTextDatum(middle_center);
    fb.setFont(&fonts::DejaVu18);
    fb.setTextColor(C_WHITE);
    fb.drawString("Overview", 120, 100);
    fb.setFont(&fonts::DejaVu12);
    fb.setTextColor(C_GRAY);
    fb.drawString("No route or trip yet", 120, 128);
    drawStatusDots();
    return;
  }
  if (havePos) {
    pj.p(lat, lon, rx, ry);
    minx = min(minx, rx); maxx = max(maxx, rx); miny = min(miny, ry); maxy = max(maxy, ry);
  }
  float w = max(maxx - minx, 50.0f), h = max(maxy - miny, 50.0f);
  float scale = min(176.0f / w, 140.0f / h);
  if (scale > 1.5f) scale = 1.5f;
  Xf xf;
  xf.set(120, 112, scale, 0, (minx + maxx) / 2, (miny + maxy) / 2);
  float worldR = 180.0f / scale;
  drawRoads(xf, worldR, true);
  if (!route.loaded) drawTrail(xf, pj);
  drawRoute(xf, 2.2f, true);
  if (route.loaded) {
    float sx, sy, dx, dy;
    xf.to(route.px[0], route.py[0], sx, sy);
    fb.fillSmoothCircle((int)sx, (int)sy, 4, C_WHITE);
    fb.fillSmoothCircle((int)sx, (int)sy, 2, C_GREEN);
    xf.to(route.px[route.np - 1], route.py[route.np - 1], dx, dy);
    drawDestPin(dx, dy);
  }
  if (havePos) {
    float px, py;
    xf.to(rx, ry, px, py);
    drawRider(px, py, app.headingKnown ? app.heading : 0, 10, app.headingKnown);
  }
  drawStatusDots();

  fb.setTextDatum(middle_center);
  fb.setFont(&fonts::DejaVu12);
  fb.setTextColor(C_GRAY);
  if (route.loaded) {
    drawFit(route.destName[0] ? route.destName : "Destination", 120, 22, 120);
    float rem = nav.snapped ? nav.remaining : route.total;
    fmtDist(rem, a, sizeof(a));
    fmtEta(route.duration * rem / max(route.total, 1.0f), b, sizeof(b));
    char sp[8];
    snprintf(sp, sizeof(sp), "%d", (int)lroundf(gpsData.speedKmh));
    bottomPill(a, "LEFT", sp, "km/h", b, gpsData.timeOk ? "ARRIVE" : "ETA");
  } else {
    fb.drawString("Trip track", 120, 22);
    char sp[8];
    snprintf(sp, sizeof(sp), "%d", (int)lroundf(gpsData.speedKmh));
    fmtDist(trip.distM, a, sizeof(a));
    bottomPill(a, "TRIP", sp, "km/h", "", "");
  }
}

static void viewDash() {
  fb.fillScreen(C_BG);
  float v = gpsData.speedKmh;
  float frac = constrain(v / 100.0f, 0.0f, 1.0f);
  fb.fillArc(120, 120, 106, 115, 135, 405, C_PANEL_BR);
  if (frac > 0.005f) fb.fillArc(120, 120, 106, 115, 135, 135 + 270 * frac, v > 80 ? C_ORANGE : C_ROUTE);

  char b[32];
  fb.setTextDatum(middle_center);
  // clock
  fb.setFont(&fonts::DejaVu18);
  fb.setTextColor(C_WHITE);
  if (gpsData.timeOk) { int h, m; appLocalTime(h, m); snprintf(b, sizeof(b), "%02d:%02d", h, m); }
  else snprintf(b, sizeof(b), "--:--");
  fb.drawString(b, 120, 44);
  fb.setFont(&fonts::DejaVu9);
  fb.setTextColor(gpsData.fix ? rgb(40, 210, 120) : C_AMBER);
  snprintf(b, sizeof(b), gpsData.fix ? "GPS %d sats" : "GPS %d in view", gpsData.fix ? gpsData.sats : gpsData.inView);
  fb.drawString(b, 120, 64);
  // speed
  fb.setFont(&fonts::DejaVu56);
  fb.setTextColor(C_WHITE);
  snprintf(b, sizeof(b), "%d", (int)lroundf(v));
  fb.drawString(b, 120, 104);
  fb.setFont(&fonts::DejaVu12);
  fb.setTextColor(C_GRAY);
  fb.drawString("km/h", 120, 137);
  // trip
  char d[16];
  fmtDist(trip.distM, d, sizeof(d));
  uint32_t mv = trip.movingS;
  snprintf(b, sizeof(b), "%lu:%02lu", (unsigned long)(mv / 3600), (unsigned long)((mv / 60) % 60));
  fb.setFont(&fonts::DejaVu18);
  fb.setTextColor(C_WHITE);
  fb.drawString(d, 78, 166);
  fb.drawString(b, 162, 166);
  fb.setFont(&fonts::DejaVu9);
  fb.setTextColor(C_GRAY);
  fb.drawString("TRIP", 78, 184);
  fb.drawString("MOVING", 162, 184);
  float avg = mv > 0 ? trip.distM / mv * 3.6f : 0;
  snprintf(b, sizeof(b), "AVG %d  MAX %d  ALT %dm", (int)lroundf(avg), (int)lroundf(trip.maxKmh), (int)lroundf(gpsData.alt));
  fb.drawString(b, 120, 204);
}

static void viewConnect() {
  fb.fillScreen(C_BG);
  fb.setTextDatum(middle_center);
  char b[96];
  if (netStatus.mode == NET_SETUP_AP) {
    fb.setFont(&fonts::DejaVu12);
    fb.setTextColor(C_WHITE);
    fb.drawString("Wi-Fi setup", 120, 30);
    snprintf(b, sizeof(b), "WIFI:T:WPA;S:%s;P:%s;;", netStatus.apSsid, netStatus.apPass);
    fb.fillRoundRect(60, 40, 120, 120, 6, C_WHITE);
    fb.qrcode(b, 70, 50, 100, 3);
    fb.setFont(&fonts::DejaVu12);
    fb.setTextColor(C_WHITE);
    fb.drawString(netStatus.apSsid, 120, 172);
    snprintf(b, sizeof(b), "Password  %s", netStatus.apPass);
    fb.setTextColor(rgb(120, 200, 255));
    fb.drawString(b, 120, 189);
    fb.setFont(&fonts::DejaVu9);
    fb.setTextColor(C_GRAY);
    fb.drawString("Join, then open 192.168.4.1", 120, 205);
    if (netStatus.message[0]) drawFit(netStatus.message, 120, 218, 120);
  } else if (netStatus.mode == NET_CONNECTED) {
    fb.setFont(&fonts::DejaVu12);
    fb.setTextColor(C_WHITE);
    fb.drawString("Scan with phone", 120, 30);
    snprintf(b, sizeof(b), "http://%s/", netStatus.ip);
    fb.fillRoundRect(60, 40, 120, 120, 6, C_WHITE);
    fb.qrcode(b, 70, 50, 100, 2);
    fb.setFont(&fonts::DejaVu18);
    fb.setTextColor(rgb(120, 200, 255));
    fb.drawString(netStatus.ip, 120, 176);
    fb.setFont(&fonts::DejaVu9);
    fb.setTextColor(C_GRAY);
    fb.drawString("or http://" HOSTNAME ".local", 120, 196);
    snprintf(b, sizeof(b), "on %s", netStatus.ssid);
    drawFit(b, 120, 210, 124);
  } else {
    fb.setFont(&fonts::DejaVu18);
    fb.setTextColor(C_WHITE);
    fb.drawString("Connecting...", 120, 92);
    fb.setFont(&fonts::DejaVu12);
    fb.setTextColor(rgb(120, 200, 255));
    drawFit(netStatus.ssid, 120, 118, 170);
    fb.setFont(&fonts::DejaVu9);
    fb.setTextColor(C_GRAY);
    fb.drawString("Turn on your phone hotspot", 120, 146);
    fb.drawString("Hold button 6 s for Wi-Fi setup", 120, 162);
  }
  drawStatusDots();
}

static void drawOverlays() {
  uint32_t now = millis();
  if (app.toast[0] && (int32_t)(app.toastUntil - now) > 0) {
    uint16_t col = app.toastColor ? app.toastColor : C_SLATE;
    fb.fillSmoothRoundRect(26, 100, 188, 40, 20, col);
    fb.setFont(&fonts::DejaVu18);
    fb.setTextDatum(middle_center);
    fb.setTextColor(C_WHITE);
    drawFit(app.toast, 120, 120, 170);
  }
  if (app.holdMs >= 1000) {
    float f = constrain((app.holdMs - 1000) / 5000.0f, 0.0f, 1.0f);
    bool setup = app.holdMs >= 6000;
    fb.fillArc(120, 120, 112, 119, -90, -90 + 360 * f, setup ? C_BLUE : C_GREEN);
    fb.fillSmoothRoundRect(36, 96, 168, 48, 24, C_PANEL);
    fb.setTextDatum(middle_center);
    fb.setFont(&fonts::DejaVu12);
    fb.setTextColor(C_WHITE);
    fb.drawString(setup ? "Release: Wi-Fi setup" : "Release: change zoom", 120, 112);
    fb.setFont(&fonts::DejaVu9);
    fb.setTextColor(C_GRAY);
    fb.drawString(setup ? "" : "keep holding for Wi-Fi setup", 120, 130);
  }
}

// ---------------------------------------------------------------- public
void uiBegin() {
#ifndef HOST_PREVIEW
  lcd.init();
  lcd.setRotation(0);
  lcd.fillScreen(TFT_BLACK);
#endif
  fb.setColorDepth(16);
  if (!fb.createSprite(240, 240)) {
    fb.setColorDepth(8); // not enough RAM: fall back to 8-bit colour
    fb.createSprite(240, 240);
  }
  fb.setTextWrap(false);
}

void uiSplash(const char *line1, const char *line2) {
  fb.fillScreen(C_BG);
  drawRider(120, 90, 0, 26, true);
  fb.setTextDatum(middle_center);
  fb.setFont(&fonts::DejaVu24);
  fb.setTextColor(C_WHITE);
  fb.drawString("Bike GPS", 120, 142);
  fb.setFont(&fonts::DejaVu12);
  fb.setTextColor(C_GRAY);
  fb.drawString(line1, 120, 170);
  if (line2) fb.drawString(line2, 120, 188);
#ifndef HOST_PREVIEW
  fb.pushSprite(0, 0);
#endif
}

void uiRender() {
  switch (app.view) {
  case VIEW_OVERVIEW: viewOverview(); break;
  case VIEW_DASH: viewDash(); break;
  case VIEW_CONNECT: viewConnect(); break;
  default: viewNav(); break;
  }
  drawOverlays();
#ifndef HOST_PREVIEW
  fb.pushSprite(0, 0);
#endif
}
