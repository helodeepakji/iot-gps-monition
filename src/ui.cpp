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
// Map themes (selectable from the phone app, stored on the device).
// Index 0 = Auto: Day theme in daylight, Night theme after dark (by GPS clock).
struct ThemeColors {
  uint8_t bg[3], road0[3], road1[3], road2[3], route[3], routeOl[3], done[3], trail[3];
  uint8_t text[3], text2[3], dim[3], panel[3], panelBr[3], ring[3];
  uint8_t park[3], water[3], bldg[3];
};
static const ThemeColors THEMES[THEME_COUNT] = {
  // Auto (placeholder, resolved to Night/Day at runtime)
  {},
  // 1 Night (dark map like Google Maps night: grey streets, green parks, blue water, glowing route)
  {{40, 45, 54}, {112, 120, 134}, {94, 102, 116}, {80, 88, 102}, {64, 164, 255}, {24, 74, 150}, {96, 104, 124}, {40, 120, 140},
   {245, 248, 252}, {160, 170, 186}, {96, 104, 120}, {26, 31, 40}, {62, 70, 84}, {0, 0, 0},
   {40, 84, 58}, {42, 88, 170}, {58, 64, 77}},
  // 2 Day (light, Google-Maps-like)
  {{232, 234, 237}, {255, 205, 110}, {255, 255, 255}, {252, 252, 252}, {26, 115, 232}, {150, 190, 245}, {150, 160, 175}, {90, 160, 190},
   {28, 34, 44}, {96, 106, 120}, {140, 150, 162}, {255, 255, 255}, {200, 206, 214}, {170, 178, 188},
   {196, 230, 198}, {160, 205, 250}, {214, 217, 223}},
  // 3 Navy (Google night navigation)
  {{23, 33, 54}, {150, 125, 85}, {96, 114, 144}, {70, 86, 114}, {100, 180, 255}, {20, 60, 130}, {80, 95, 125}, {60, 140, 160},
   {240, 244, 250}, {150, 166, 190}, {92, 106, 130}, {30, 42, 66}, {58, 74, 104}, {10, 16, 30},
   {30, 66, 62}, {20, 72, 150}, {36, 48, 74}},
  // 4 AMOLED (pure black, saves battery, best at night)
  {{0, 0, 0}, {140, 140, 140}, {105, 105, 105}, {78, 78, 78}, {0, 170, 255}, {0, 50, 110}, {60, 60, 70}, {0, 120, 120},
   {255, 255, 255}, {150, 150, 150}, {90, 90, 90}, {16, 16, 16}, {50, 50, 50}, {0, 0, 0},
   {0, 52, 26}, {0, 44, 100}, {30, 30, 30}},
  // 5 Contrast (strong lines for bright sunlight)
  {{0, 0, 0}, {255, 220, 0}, {230, 230, 230}, {150, 150, 150}, {0, 230, 255}, {0, 0, 0}, {90, 90, 90}, {0, 200, 120},
   {255, 255, 255}, {210, 210, 210}, {140, 140, 140}, {0, 0, 0}, {255, 255, 255}, {255, 255, 255},
   {0, 80, 0}, {0, 70, 170}, {45, 45, 45}},
  // 6 Mono (white route on black, thin grey side roads, turn + distance at the bottom)
  {{0, 0, 0}, {160, 160, 160}, {135, 135, 135}, {110, 110, 110}, {255, 255, 255}, {0, 0, 0}, {70, 70, 70}, {40, 40, 40},
   {255, 255, 255}, {160, 160, 160}, {90, 90, 90}, {0, 0, 0}, {60, 60, 60}, {0, 0, 0},
   {22, 22, 22}, {38, 38, 38}, {16, 16, 16}},
};

static uint16_t C_BG, C_ROAD0, C_ROAD1, C_ROAD2, C_ROUTE, C_ROUTE_OL, C_DONE, C_TRAIL;
static uint16_t C_TEXT, C_GRAY, C_DIM, C_PANEL, C_PANEL_BR, C_RING, C_PARK, C_WATER, C_BLDG;
static bool themeRing = false;   // draw a bezel ring around the round screen
static bool themeMono = false;   // picture-style layout: no banner, turn + distance at the bottom
static float roadScale = 1.0f;   // side-road width factor
static uint16_t C_MARK, C_MARK_OL; // rider marker fill / outline
static int8_t themeApplied = -1;

static inline uint16_t rgb3(const uint8_t c[3]) { return rgb(c[0], c[1], c[2]); }

static uint8_t resolveTheme(uint8_t t) {
  if (t >= THEME_COUNT) t = THEME_NIGHT;
  if (t != THEME_AUTO) return t;
  if (!gpsData.timeOk) return THEME_NIGHT;
  int h, m;
  appLocalTime(h, m);
  int mins = h * 60 + m;
  return (mins >= 6 * 60 + 15 && mins < 18 * 60 + 30) ? THEME_DAY : THEME_NIGHT;
}

static void applyTheme() {
  uint8_t t = resolveTheme(app.theme);
  if (t == themeApplied) return;
  themeApplied = t;
  const ThemeColors &T = THEMES[t];
  C_BG = rgb3(T.bg); C_ROAD0 = rgb3(T.road0); C_ROAD1 = rgb3(T.road1); C_ROAD2 = rgb3(T.road2);
  C_ROUTE = rgb3(T.route); C_ROUTE_OL = rgb3(T.routeOl); C_DONE = rgb3(T.done); C_TRAIL = rgb3(T.trail);
  C_TEXT = rgb3(T.text); C_GRAY = rgb3(T.text2); C_DIM = rgb3(T.dim); C_PANEL = rgb3(T.panel); C_PANEL_BR = rgb3(T.panelBr);
  C_RING = rgb3(T.ring); C_PARK = rgb3(T.park); C_WATER = rgb3(T.water); C_BLDG = rgb3(T.bldg);
  themeRing = t == THEME_DAY || t == THEME_CONTRAST;
  themeMono = t == THEME_MONO;
  roadScale = themeMono ? 0.55f : 1.0f;
  C_MARK = themeMono ? rgb(255, 255, 255) : rgb(35, 115, 245);
  C_MARK_OL = themeMono ? rgb(70, 70, 70) : rgb(245, 248, 252);
}

// fixed colours (banners, pins, markers): same in every theme
static const uint16_t C_WHITE    = rgb(245, 248, 252);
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
  float roadW[5] = {7.0f, 5.0f, 3.5f, 6.0f, 1.6f}; // half-widths in metres (3 river, 4 stream)
  uint16_t cols[5] = {C_ROAD0, C_ROAD1, C_ROAD2, C_WATER, C_WATER};
  // water lines first (bridges cross them), then minor roads, major on top
  static const int order[5] = {4, 3, 2, 1, 0};
  for (int oi = 0; oi < 5; oi++) {
    int cls = order[oi];
    if (thin && cls >= 3) continue;
    float r = thin ? 0 : roadW[cls] * xf.s * (cls >= 3 ? 1.0f : roadScale);
    if (r > 5) r = 5;
    if (!thin && r < 0.9f && (cls == 0 || cls == 3)) r = 1.0f;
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

// Scanline fill of a screen-space polygon (even-odd rule), clipped to the 240x240 sprite.
static void fillPolyScreen(const float *xs, const float *ys, int n, uint16_t col) {
  float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
  for (int i = 0; i < n; i++) {
    if (xs[i] < x0) x0 = xs[i];
    if (xs[i] > x1) x1 = xs[i];
    if (ys[i] < y0) y0 = ys[i];
    if (ys[i] > y1) y1 = ys[i];
  }
  if (x1 < 0 || x0 > 239 || y1 < 0 || y0 > 239) return;
  int ya = (int)ceilf(y0 - 0.5f), yb = (int)floorf(y1 - 0.5f);
  if (ya < 0) ya = 0;
  if (yb > 239) yb = 239;
  static float cross[64];
  for (int y = ya; y <= yb; y++) {
    float sy = y + 0.5f;
    int k = 0;
    for (int i = 0, j = n - 1; i < n; j = i++) {
      if ((ys[i] <= sy) != (ys[j] <= sy) && k < 64)
        cross[k++] = xs[i] + (sy - ys[i]) * (xs[j] - xs[i]) / (ys[j] - ys[i]);
    }
    for (int a = 1; a < k; a++) { float v = cross[a]; int b = a - 1; while (b >= 0 && cross[b] > v) { cross[b + 1] = cross[b]; b--; } cross[b + 1] = v; }
    for (int a = 0; a + 1 < k; a += 2) {
      int xa = (int)ceilf(cross[a] - 0.5f), xb = (int)floorf(cross[a + 1] - 0.5f);
      if (xa < 0) xa = 0;
      if (xb > 239) xb = 239;
      if (xb >= xa) fb.drawFastHLine(xa, y, xb - xa + 1, col);
    }
  }
}

// Parks, water and buildings. Buildings only when zoomed in (they would be specks otherwise).
static void drawAreas(const Xf &xf, float worldR) {
  if (!route.na) return;
  float vx0 = xf.ox - worldR, vx1 = xf.ox + worldR, vy0 = xf.oy - worldR, vy1 = xf.oy + worldR;
  static float sx[256], sy[256];
  static const uint8_t passes[3] = {AREA_GREEN, AREA_WATER, AREA_BUILDING};
  for (uint8_t pi = 0; pi < 3; pi++) {
    uint8_t kind = passes[pi];
    if (kind == AREA_BUILDING && xf.s < 0.55f) continue;
    uint16_t col = kind == AREA_GREEN ? C_PARK : kind == AREA_WATER ? C_WATER : C_BLDG;
    for (uint16_t i = 0; i < route.na; i++) {
      const AreaPoly &a = route.areas[i];
      if (a.kind != kind || a.maxx < vx0 || a.minx > vx1 || a.maxy < vy0 || a.miny > vy1) continue;
      for (uint8_t k = 0; k < a.len; k++) xf.to(route.ax[a.start + k], route.ay[a.start + k], sx[k], sy[k]);
      fillPolyScreen(sx, sy, a.len, col);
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
    float r = pass == 0 ? rMain + 2.6f : rMain;   // wide darker pass = glow / outline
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
    fb.fillSmoothCircle((int)cx, (int)cy, (int)(size * 0.75f), C_MARK_OL);
    fb.fillSmoothCircle((int)cx, (int)cy, (int)(size * 0.55f), C_MARK);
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
  fb.fillTriangle(x1, y1, x2, y2, x3, y3, C_MARK_OL);
  fb.fillTriangle(x1, y1, x4, y4, x3, y3, C_MARK_OL);
  P(0, 11 * k, x1, y1); P(-8 * k, -7 * k, x2, y2); P(0, -3 * k, x3, y3); P(8 * k, -7 * k, x4, y4);
  fb.fillTriangle(x1, y1, x2, y2, x3, y3, C_MARK);
  fb.fillTriangle(x1, y1, x4, y4, x3, y3, C_MARK);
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

static uint16_t gpsColor() { // green: position ok, amber: searching, red: module not readable
  return gpsData.fix ? rgb(40, 210, 120) : gpsData.diag >= GPS_SEARCHING ? C_AMBER : C_RED;
}

static void drawStatusDots() {
  uint16_t g = gpsColor();
  fb.fillSmoothCircle(22, 160, 4, g);
  uint16_t w = netStatus.mode == NET_CONNECTED ? rgb(40, 210, 120) : (netStatus.mode == NET_DIRECT && netStatus.stations ? rgb(40, 210, 120) :
               netStatus.mode == NET_SETUP_AP || netStatus.mode == NET_DIRECT ? C_BLUE : C_DIM);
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
  fb.setTextColor(C_TEXT);
  fb.drawString(center, 120, 193);
  fb.setFont(&fonts::DejaVu9);
  fb.setTextColor(C_GRAY);
  fb.drawString(centerLbl, 120, 211);
  fb.setFont(&fonts::DejaVu12);
  fb.setTextColor(C_TEXT);
  fb.drawString(leftVal, 76, 193);
  fb.drawString(rightVal, 164, 193);
  fb.setFont(&fonts::DejaVu9);
  fb.setTextColor(C_GRAY);
  fb.drawString(leftLbl, 76, 207);
  fb.drawString(rightLbl, 164, 207);
}

static void banner(uint16_t col, const char *line1, const char *line2) {
  bool two = line2 && *line2;
  fb.fillSmoothRoundRect(36, 32, 168, two ? 44 : 40, 16, col);
  fb.setTextDatum(middle_center);
  fb.setFont(&fonts::DejaVu18);
  fb.setTextColor(C_WHITE);
  drawFit(line1, 120, two ? 46 : 52, 150);
  if (two) {
    fb.setFont(&fonts::DejaVu9);
    drawFit(line2, 120, 65, 146);
  }
}

// Top status row: GPS target icon, fix state, satellite bars.
static void statusRow() {
  uint16_t c = gpsColor();
  const char *t = gpsData.phone ? "PHONE GPS" : gpsData.diag < GPS_SEARCHING && !gpsData.fix ? "NO GPS" : !gpsData.fix ? "SEARCHING" : gpsData.sats >= 4 ? "3D FIX" : "2D FIX";
  fb.setFont(&fonts::DejaVu9);
  int tw = fb.textWidth(t), w = 12 + 5 + tw + 6 + 14;
  int x = 120 - w / 2, y = 19;
  fb.fillSmoothRoundRect(x - 7, y - 8, w + 14, 16, 8, C_PANEL);
  fb.drawCircle(x + 5, y, 4, c);
  fb.fillCircle(x + 5, y, 1, c);
  fb.drawFastVLine(x + 5, y - 7, 2, c); fb.drawFastVLine(x + 5, y + 6, 2, c);
  fb.drawFastHLine(x - 2, y, 2, c);    fb.drawFastHLine(x + 11, y, 2, c);
  fb.setTextDatum(middle_left);
  fb.setTextColor(C_GRAY);
  fb.drawString(t, x + 17, y + 1);
  int lvl = !gpsData.fix ? 0 : gpsData.phone ? (gpsData.acc <= 10 ? 4 : gpsData.acc <= 20 ? 3 : gpsData.acc <= 40 ? 2 : 1) : gpsData.sats >= 10 ? 4 : gpsData.sats >= 8 ? 3 : gpsData.sats >= 6 ? 2 : 1;
  int bx = x + 17 + tw + 6;
  for (int i = 0; i < 4; i++) { int h = 3 + i * 2; fb.fillRect(bx + i * 4, y + 4 - h, 3, h, i < lvl ? c : C_DIM); }
}

// One-line green turn banner: arrow, distance, street name.
static void turnBanner(int kind, int ang, int ex, const char *name, float dist) {
  char a[24], b[40];
  fmtDist(dist, a, sizeof(a));
  if (kind == STEP_ROUNDABOUT && !*name) { snprintf(b, sizeof(b), "Exit %d", ex); name = b; }
  fb.setFont(&fonts::DejaVu18);
  int dw = fb.textWidth(a);
  fb.setFont(&fonts::DejaVu12);
  int nx = 84 + dw + 12;
  bool oneLine = !*name || nx + fb.textWidth(name) <= 200;
  if (oneLine) {           // "-> 120 m . Oak Ridge"
    fb.fillSmoothRoundRect(36, 32, 168, 42, 16, C_GREEN);
    drawTurnIcon(60, 53, kind, ang, ex, C_WHITE);
    fb.setTextDatum(middle_left);
    fb.setFont(&fonts::DejaVu18);
    fb.setTextColor(C_WHITE);
    fb.drawString(a, 84, 53);
    if (*name) {
      fb.fillCircle(84 + dw + 6, 53, 2, C_WHITE);
      fb.setFont(&fonts::DejaVu12);
      fb.drawString(name, nx, 54);
    }
  } else {                 // long street name goes on a second line
    fb.fillSmoothRoundRect(36, 32, 168, 52, 18, C_GREEN);
    drawTurnIcon(58, 58, kind, ang, ex, C_WHITE);
    fb.setTextDatum(middle_left);
    fb.setFont(&fonts::DejaVu18);
    fb.setTextColor(C_WHITE);
    fb.drawString(a, 82, 49);
    fb.setFont(&fonts::DejaVu12);
    drawFit(name, 82, 71, 116);
  }
}

// "12 min . 1.8 km . 14:32" pill (dots drawn as circles: the fonts are ASCII only).
static void infoPill(float etaS, float remM) {
  char t1[16], t2[16], t3[16];
  int mins = (int)lroundf(etaS / 60.0f);
  if (mins < 60) snprintf(t1, sizeof(t1), "%d min", mins < 1 ? 1 : mins);
  else snprintf(t1, sizeof(t1), "%dh %02dm", mins / 60, mins % 60);
  fmtDist(remM, t2, sizeof(t2));
  if (gpsData.timeOk) { int h, m; appLocalTime(h, m); int a = (h * 60 + m + mins) % 1440; snprintf(t3, sizeof(t3), "%02d:%02d", a / 60, a % 60); }
  else t3[0] = 0;
  fb.fillSmoothRoundRect(42, 180, 156, 28, 14, C_PANEL);
  fb.drawRoundRect(42, 180, 156, 28, 14, C_PANEL_BR);
  const lgfx::IFont *f = &fonts::DejaVu12;
  fb.setFont(f);
  const int gap = 12;
  int w = fb.textWidth(t1) + gap + fb.textWidth(t2) + (t3[0] ? gap + fb.textWidth(t3) : 0);
  if (w > 146) { f = &fonts::DejaVu9; fb.setFont(f); w = fb.textWidth(t1) + gap + fb.textWidth(t2) + (t3[0] ? gap + fb.textWidth(t3) : 0); }
  int x = 120 - w / 2, y = 195;
  fb.setTextDatum(middle_left);
  fb.setTextColor(C_TEXT);
  const char *parts[3] = {t1, t2, t3};
  for (int i = 0; i < 3 && parts[i][0]; i++) {
    if (i) { fb.fillCircle(x + gap / 2 - 1, y - 1, 1, C_GRAY); x += gap; }
    fb.drawString(parts[i], x, y);
    x += fb.textWidth(parts[i]);
  }
}

// Speed in a small round badge on the left of the map.
static void speedBadge() {
  char sp[8];
  snprintf(sp, sizeof(sp), "%d", (int)lroundf(gpsData.speedKmh));
  fb.fillSmoothCircle(40, 138, 20, C_PANEL);
  fb.drawCircle(40, 138, 20, C_PANEL_BR);
  fb.setTextDatum(middle_center);
  fb.setFont(&fonts::DejaVu18);
  fb.setTextColor(C_TEXT);
  fb.drawString(sp, 40, 134);
  fb.setFont(&fonts::DejaVu9);
  fb.setTextColor(C_GRAY);
  fb.drawString("km/h", 40, 149);
}

// Battery icon + percent (only when a battery sense pin is wired, see config.h).
static void batteryRow(int y) {
  if (app.batteryPct < 0) return;
  int p = app.batteryPct;
  uint16_t c = p > 30 ? rgb(40, 210, 120) : p > 15 ? C_AMBER : C_RED;
  char t[8];
  snprintf(t, sizeof(t), "%d%%", p);
  fb.setFont(&fonts::DejaVu9);
  int w = 18 + 5 + fb.textWidth(t), x = 120 - w / 2;
  fb.drawRoundRect(x, y - 4, 16, 9, 2, C_GRAY);
  fb.fillRect(x + 16, y - 2, 2, 5, C_GRAY);
  int fw = (12 * p + 50) / 100;
  if (fw > 0) fb.fillRect(x + 2, y - 2, fw, 5, c);
  fb.setTextDatum(middle_left);
  fb.setTextColor(C_GRAY);
  fb.drawString(t, x + 23, y + 1);
}

static float speedZoomMeters() {
  if (app.zoom > 0) return ZOOM_LEVELS[app.zoom];
  float v = gpsData.speedKmh;
  float R = v < 25 ? 160 : v < 50 ? 300 : 500;
  bool turnAhead = route.loaded && nav.snapped && !nav.offRoute && nav.nextStep >= 0;
  if (themeMono && turnAhead && nav.nextDist < 400) {
    float want = constrain(nav.nextDist * 1.35f, 110.0f, 500.0f); // keep the next turn and its side roads on screen
    if (R > want || nav.nextDist * 1.15f > R) R = want;
  } else if (turnAhead && nav.nextDist < 250 && R > 150) R = 150;
  return R;
}

// Mono layout: turn arrow + big distance at the bottom, a progress arc along the
// bottom edge that fills as the turn gets close, speed at the top.
static void monoTurnPanel() {
  int kind = STEP_ARRIVE, ang = 0, ex = 0;
  const char *name = route.destName;
  float legLen = route.total;
  if (nav.nextStep >= 0) {
    const NavStep &s = route.steps[nav.nextStep];
    kind = s.kind; ang = s.angle; ex = s.exitNo; name = s.name;
    legLen = s.at - (nav.nextStep > 0 ? route.steps[nav.nextStep - 1].at : 0.0f);
  }
  float span = constrain(legLen, 50.0f, 800.0f);    // the arc covers the last 800 m before the turn
  float f = constrain(1.0f - nav.nextDist / span, 0.0f, 1.0f);

  fb.fillRect(0, 160, 240, 80, C_BG);               // map stops above the turn panel
  fb.fillArc(120, 120, 112, 117, 45, 135, C_DIM);   // 0 deg = 3 o'clock, clockwise
  if (f > 0.01f) fb.fillArc(120, 120, 112, 117, 135 - 90 * f, 135, C_TEXT);

  drawTurnIcon(76, 186, kind, ang, ex, C_TEXT);
  char d[24], num[16];
  fmtDist(nav.nextDist, d, sizeof(d));
  const char *unit = strchr(d, ' ');
  size_t n = unit ? (size_t)(unit - d) : strlen(d);
  if (n >= sizeof(num)) n = sizeof(num) - 1;
  memcpy(num, d, n); num[n] = 0;
  fb.setTextDatum(middle_left);
  fb.setFont(&fonts::DejaVu40);
  fb.setTextColor(C_TEXT);
  fb.drawString(num, 102, 182);
  fb.setFont(&fonts::DejaVu12);
  fb.drawString(unit ? unit + 1 : "", 104, 207);

  char b[48];
  if (kind == STEP_ROUNDABOUT && !*name) { snprintf(b, sizeof(b), "Exit %d", ex); name = b; }
  if (!*name) {                                    // no street name: show distance left + arrival
    char l[16], e[16];
    fmtDist(nav.remaining, l, sizeof(l));
    fmtEta(nav.etaSeconds(route), e, sizeof(e));
    snprintf(b, sizeof(b), "%s  -  %s", l, e);
    name = b;
  }
  fb.setTextDatum(middle_center);
  fb.setFont(&fonts::DejaVu9);
  fb.setTextColor(C_GRAY);
  drawFit(name, 120, 221, 98);

  // speed at the top on a small dark pill so street lines don't run through it
  char sp[16];
  snprintf(sp, sizeof(sp), "%d km/h", (int)lroundf(gpsData.speedKmh));
  fb.setFont(&fonts::DejaVu18);
  int w = fb.textWidth(sp) + 20;
  fb.fillSmoothRoundRect(120 - w / 2, 12, w, 26, 13, C_BG);
  fb.setTextColor(C_TEXT);
  fb.drawString(sp, 120, 26);
}

// ---------------------------------------------------------------- views
static void viewNav() {
  fb.fillScreen(C_BG);
  const bool mono = themeMono && route.loaded && nav.snapped && !nav.offRoute && !nav.arrived;
  const int RY = mono ? 128 : 150;                  // rider position on screen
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
    xf.set(120, RY, scale, heading, wx, wy);
    float worldR = 170.0f / scale;
    drawAreas(xf, worldR);
    drawRoads(xf, worldR, false);
    drawTrail(xf, pj);
    float rr = constrain(6.0f * scale, 3.0f, 5.5f) * (mono ? 1.3f : 1.0f);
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
    if (app.headingKnown && !mono) drawNorth(heading);
    drawRider(120, RY, 0, 14, app.headingKnown);
  }
  drawStatusDots();

  char a[24], b[48];
  // ---- top banner ----
  if (!gpsData.fix && !havePos) {
    if (gpsData.diag >= GPS_SEARCHING) snprintf(b, sizeof(b), "%d satellites in view", gpsData.inView);
    else snprintf(b, sizeof(b), gpsData.diag == GPS_GARBLED ? "Bad GPS data" : "No data from GPS");
    banner(C_SLATE, "Finding GPS...", b);
  } else if (route.loaded && nav.arrived) {
    banner(C_GREEN, "Arrived", route.destName);
  } else if (route.loaded && nav.offRoute) {
    banner(C_ORANGE, "Off route", netPhoneActive() ? "Rerouting..." : "Follow dashed line");
  } else if (mono) {
    monoTurnPanel();
    drawStatusDots();
    return;
  } else if (route.loaded && nav.snapped) {
    int kind = STEP_ARRIVE, ang = 0, ex = 0;
    const char *name = route.destName;
    if (nav.nextStep >= 0) {
      const NavStep &s = route.steps[nav.nextStep];
      kind = s.kind; ang = s.angle; ex = s.exitNo; name = s.name;
    }
    turnBanner(kind, ang, ex, name, nav.nextDist);
    statusRow();
    speedBadge();
    infoPill(nav.etaSeconds(route), nav.remaining);
    batteryRow(222);
    return;
  } else if (route.loaded) {
    banner(C_SLATE, gpsData.fix ? "Locating..." : "Waiting for GPS", route.destName);
  } else {
    if (netStatus.mode == NET_CONNECTED) snprintf(b, sizeof(b), "Open %s", netStatus.ip);
    else if (netStatus.mode == NET_SETUP_AP) snprintf(b, sizeof(b), "Wi-Fi setup: press button");
    else if (netStatus.mode == NET_DIRECT) snprintf(b, sizeof(b), netStatus.stations ? "Open %s" : "Join %s", netStatus.stations ? netStatus.ip : netStatus.apSsid);
    else snprintf(b, sizeof(b), "Looking for Wi-Fi");
    banner(C_SLATE, "No destination", b);
  }
  statusRow();
  (void)a;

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
    fb.setTextColor(C_TEXT);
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
  drawAreas(xf, worldR);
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
  fb.setTextColor(C_TEXT);
  if (gpsData.timeOk) { int h, m; appLocalTime(h, m); snprintf(b, sizeof(b), "%02d:%02d", h, m); }
  else snprintf(b, sizeof(b), "--:--");
  fb.drawString(b, 120, 44);
  fb.setFont(&fonts::DejaVu9);
  fb.setTextColor(gpsData.fix ? rgb(40, 210, 120) : C_AMBER);
  if (gpsData.phone) snprintf(b, sizeof(b), "Phone GPS %d m", (int)lroundf(gpsData.acc));
  else snprintf(b, sizeof(b), gpsData.fix ? "GPS %d sats" : "GPS %d in view", gpsData.fix ? gpsData.sats : gpsData.inView);
  fb.drawString(b, 120, 64);
  // speed
  fb.setFont(&fonts::DejaVu56);
  fb.setTextColor(C_TEXT);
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
  fb.setTextColor(C_TEXT);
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
    fb.setTextColor(C_TEXT);
    fb.drawString("Wi-Fi setup", 120, 30);
    snprintf(b, sizeof(b), "WIFI:T:WPA;S:%s;P:%s;;", netStatus.apSsid, netStatus.apPass);
    fb.fillRoundRect(60, 40, 120, 120, 6, C_WHITE);
    fb.qrcode(b, 70, 50, 100, 3);
    fb.setFont(&fonts::DejaVu12);
    fb.setTextColor(C_TEXT);
    fb.drawString(netStatus.apSsid, 120, 172);
    snprintf(b, sizeof(b), "Password  %s", netStatus.apPass);
    fb.setTextColor(rgb(120, 200, 255));
    fb.drawString(b, 120, 189);
    fb.setFont(&fonts::DejaVu9);
    fb.setTextColor(C_GRAY);
    fb.drawString("Join, then open 192.168.4.1", 120, 205);
    if (netStatus.message[0]) drawFit(netStatus.message, 120, 218, 120);
  } else if (netStatus.mode == NET_DIRECT) {
    // step 1: join the network, step 2 (phone is on it): open the page
    bool on = netStatus.stations > 0;
    fb.setFont(&fonts::DejaVu12);
    fb.setTextColor(C_TEXT);
    fb.drawString(on ? "2. Open the page" : "1. Connect phone", 120, 30);
    if (on) snprintf(b, sizeof(b), "https://%s/?gps=1", netStatus.ip);
    else snprintf(b, sizeof(b), "WIFI:T:WPA;S:%s;P:%s;;", netStatus.apSsid, netStatus.apPass);
    fb.fillRoundRect(60, 40, 120, 120, 6, C_WHITE);
    fb.qrcode(b, 70, 50, 100, on ? 2 : 3);
    fb.setTextColor(on ? rgb(120, 200, 255) : C_TEXT);
    fb.drawString(on ? netStatus.ip : netStatus.apSsid, 120, 172);
    if (!on) {
      snprintf(b, sizeof(b), "Password  %s", netStatus.apPass);
      fb.setTextColor(rgb(120, 200, 255));
      fb.drawString(b, 120, 189);
    }
    fb.setFont(&fonts::DejaVu9);
    fb.setTextColor(C_GRAY);
    fb.drawString(on ? "Phone connected" : "Scan with the camera", 120, on ? 190 : 205);
  } else if (netStatus.mode == NET_CONNECTED) {
    fb.setFont(&fonts::DejaVu12);
    fb.setTextColor(C_TEXT);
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
    fb.setTextColor(C_TEXT);
    fb.drawString("Connecting...", 120, 92);
    fb.setFont(&fonts::DejaVu12);
    fb.setTextColor(rgb(120, 200, 255));
    drawFit(netStatus.ssid, 120, 118, 170);
    fb.setFont(&fonts::DejaVu9);
    fb.setTextColor(C_GRAY);
    fb.drawString("Not here? Direct link follows", 120, 146);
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
    fb.setTextColor(C_TEXT);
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
  applyTheme();
  fb.fillScreen(C_BG);
  drawRider(120, 90, 0, 26, true);
  fb.setTextDatum(middle_center);
  fb.setFont(&fonts::DejaVu24);
  fb.setTextColor(C_TEXT);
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
  applyTheme();
  switch (app.view) {
  case VIEW_OVERVIEW: viewOverview(); break;
  case VIEW_DASH: viewDash(); break;
  case VIEW_CONNECT: viewConnect(); break;
  default: viewNav(); break;
  }
  if (themeRing) fb.fillArc(120, 120, 117, 120, 0, 360, C_RING); // bezel ring on light themes
  drawOverlays();
#ifndef HOST_PREVIEW
  fb.pushSprite(0, 0);
#endif
}
