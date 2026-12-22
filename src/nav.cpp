#include "nav.h"
#include "config.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const float OFF_ROUTE_M = 40.0f;   // farther than this = off route
static const float BACK_ON_M = 25.0f;     // closer than this = back on route
static const uint8_t OFF_ROUTE_FIXES = 4; // consecutive fixes before flagging
static const float ARRIVE_M = 30.0f;

float navBearingDeg(float dx, float dy) {
  float b = atan2f(dx, dy) * 180.0f / (float)M_PI;
  return b < 0 ? b + 360.0f : b;
}

double navHaversine(double lat1, double lon1, double lat2, double lon2) {
  const double R = 6371000.0, d2r = M_PI / 180.0;
  double dLat = (lat2 - lat1) * d2r, dLon = (lon2 - lon1) * d2r;
  double a = sin(dLat / 2) * sin(dLat / 2) + cos(lat1 * d2r) * cos(lat2 * d2r) * sin(dLon / 2) * sin(dLon / 2);
  return 2 * R * asin(sqrt(a));
}

// ---------------------------------------------------------------- Route
Route::Route() : px(nullptr), py(nullptr), cum(nullptr), steps(nullptr), rx(nullptr), ry(nullptr), ways(nullptr), ax(nullptr), ay(nullptr), areas(nullptr) {
  np = ns = nr = nw = na = nap = 0;
  clear();
}
Route::~Route() { clear(); }

void Route::clear() {
  free(px); free(py); free(cum); free(steps); free(rx); free(ry); free(ways); free(ax); free(ay); free(areas);
  px = py = cum = nullptr; steps = nullptr; rx = ry = nullptr; ways = nullptr; ax = ay = nullptr; areas = nullptr;
  np = ns = nr = nw = na = nap = 0;
  loaded = false; id = 0;
  lat0 = lon0 = 0; kx = NAV_M_PER_DEG_LON; ky = NAV_M_PER_DEG_LAT;
  destLat = destLon = 0; destName[0] = 0; strcpy(profile, "car");
  total = duration = 0;
  minx = miny = maxx = maxy = 0;
  err[0] = 0;
}

void Route::project(double lat, double lon, float &x, float &y) const {
  x = (float)((lon - lon0) * kx);
  y = (float)((lat - lat0) * ky);
}
void Route::unproject(float x, float y, double &lat, double &lon) const {
  lat = lat0 + y / ky;
  lon = lon0 + x / kx;
}

bool Route::fail(const char *m) {
  snprintf(err, sizeof(err), "%s", m);
  return false;
}

static char *skipSpaces(char *p) { while (*p == ' ' || *p == '\t') p++; return p; }

static void copyAscii(char *dst, size_t cap, const char *src) {
  size_t n = 0;
  src = skipSpaces((char *)src);
  while (*src && n + 1 < cap) {
    unsigned char c = (unsigned char)*src++;
    if (c >= 32 && c < 127) dst[n++] = (char)c;
  }
  while (n > 0 && dst[n - 1] == ' ') n--;
  dst[n] = 0;
}

bool Route::parseLine(char *line) {
  // trim CR / trailing spaces
  size_t L = strlen(line);
  while (L && (line[L - 1] == '\r' || line[L - 1] == ' ')) line[--L] = 0;
  if (!L) return true;

  if (!sawHeader) {
    if (strcmp(line, "BGR1") != 0) return fail("not a route file");
    sawHeader = true;
    return true;
  }

  char *e;
  switch (sec) {
  case SEC_PTS: {
    long xi = strtol(line, &e, 10);
    long yi = strtol(e, &e, 10);
    px[got] = (float)xi; py[got] = (float)yi;
    if (++got == want) { np = (uint16_t)want; sec = SEC_HEAD; }
    return true;
  }
  case SEC_STEPS: {
    NavStep &s = steps[got];
    long pt = strtol(line, &e, 10);
    long ang = strtol(e, &e, 10);
    long kind = strtol(e, &e, 10);
    long ex = strtol(e, &e, 10);
    if (pt < 0 || pt >= np) return fail("bad step index");
    s.pt = (uint16_t)pt;
    s.angle = (int16_t)(ang < -180 ? -180 : ang > 180 ? 180 : ang);
    s.kind = (uint8_t)(kind < 0 || kind > 3 ? 0 : kind);
    s.exitNo = (uint8_t)(ex < 0 || ex > 20 ? 0 : ex);
    s.at = 0;
    copyAscii(s.name, sizeof(s.name), e);
    if (++got == want) { ns = (uint16_t)want; sec = SEC_HEAD; }
    return true;
  }
  case SEC_WAYS: {
    long cls = strtol(line, &e, 10);
    if (nw >= MAX_ROAD_WAYS) return fail("too many ways");
    RoadWay &w = ways[nw];
    w.start = nr; w.len = 0; w.cls = (uint8_t)(cls < 0 || cls > 4 ? 2 : cls);
    w.minx = w.miny = 32767; w.maxx = w.maxy = -32767;
    while (true) {
      char *p = skipSpaces(e);
      if (!*p) break;
      long xi = strtol(p, &e, 10);
      if (e == p) break;
      char *q = e;
      long yi = strtol(q, &e, 10);
      if (e == q) break;
      if (nr >= want || w.len >= 255) return fail("road points overflow");
      long ux = lroundf(xi / 2.0f), uy = lroundf(yi / 2.0f);
      if (ux < -32760 || ux > 32760 || uy < -32760 || uy > 32760) continue; // out of range: drop
      rx[nr] = (int16_t)ux; ry[nr] = (int16_t)uy; nr++; w.len++;
      if (ux < w.minx) w.minx = (int16_t)ux;
      if (ux > w.maxx) w.maxx = (int16_t)ux;
      if (uy < w.miny) w.miny = (int16_t)uy;
      if (uy > w.maxy) w.maxy = (int16_t)uy;
    }
    if (w.len >= 2) nw++; else nr = w.start;
    if (++got == waysWanted) sec = SEC_HEAD;
    return true;
  }
  case SEC_AREAS: {
    long kind = strtol(line, &e, 10);
    if (na >= areasWanted) { sec = SEC_HEAD; return true; }
    AreaPoly &a = areas[na];
    a.start = nap; a.len = 0; a.kind = (uint8_t)(kind < 0 || kind > 2 ? AREA_GREEN : kind);
    a.minx = a.miny = 32767; a.maxx = a.maxy = -32767;
    while (true) {
      char *p = skipSpaces(e);
      if (!*p) break;
      long xi = strtol(p, &e, 10);
      if (e == p) break;
      char *q = e;
      long yi = strtol(q, &e, 10);
      if (e == q) break;
      if (nap >= want || a.len >= 255) break;           // too many points: keep what fits
      if (xi < -32760 || xi > 32760 || yi < -32760 || yi > 32760) continue;
      ax[nap] = (int16_t)xi; ay[nap] = (int16_t)yi; nap++; a.len++;
      if (xi < a.minx) a.minx = (int16_t)xi;
      if (xi > a.maxx) a.maxx = (int16_t)xi;
      if (yi < a.miny) a.miny = (int16_t)yi;
      if (yi > a.maxy) a.maxy = (int16_t)yi;
    }
    if (a.len >= 3) na++; else nap = a.start;
    if (++got == areasWanted) sec = SEC_HEAD;
    return true;
  }
  default: break;
  }

  // ---- header section ----
  char tag = line[0];
  char *p = line + 1;
  switch (tag) {
  case 'I': id = (uint32_t)strtoul(p, nullptr, 10); return true;
  case 'O':
    lat0 = strtod(p, &e); lon0 = strtod(e, &e);
    if (lat0 < -85 || lat0 > 85 || lon0 < -180 || lon0 > 180) return fail("bad origin");
    ky = NAV_M_PER_DEG_LAT;
    kx = NAV_M_PER_DEG_LON * cos(lat0 * M_PI / 180.0);
    sawOrigin = true;
    return true;
  case 'D':
    destLat = strtod(p, &e); destLon = strtod(e, &e);
    copyAscii(destName, sizeof(destName), e);
    return true;
  case 'M': {
    strtod(p, &e); // router distance (informational)
    duration = (float)strtod(e, &e);
    char prof[12] = {0};
    copyAscii(prof, sizeof(prof), e);
    if (prof[0]) strcpy(profile, prof);
    return true;
  }
  case 'P': {
    long n = strtol(p, nullptr, 10);
    if (n < 2 || n > MAX_ROUTE_POINTS) return fail("route point count");
    if (px) return fail("duplicate P");
    px = (float *)malloc(n * sizeof(float));
    py = (float *)malloc(n * sizeof(float));
    cum = (float *)malloc(n * sizeof(float));
    if (!px || !py || !cum) return fail("no memory (route)");
    want = (uint32_t)n; got = 0; sec = SEC_PTS;
    return true;
  }
  case 'S': {
    long n = strtol(p, nullptr, 10);
    if (!np) return fail("steps before points");
    if (n < 0 || n > MAX_ROUTE_STEPS) return fail("step count");
    if (n == 0) return true;
    steps = (NavStep *)calloc(n, sizeof(NavStep));
    if (!steps) return fail("no memory (steps)");
    want = (uint32_t)n; got = 0; sec = SEC_STEPS;
    return true;
  }
  case 'W': {
    long nways = strtol(p, &e, 10);
    long npts = strtol(e, &e, 10);
    if (nways <= 0 || npts <= 0) return true;
    if (nways > MAX_ROAD_WAYS) nways = MAX_ROAD_WAYS;
    if (npts > MAX_ROAD_POINTS) npts = MAX_ROAD_POINTS;
    size_t need = (size_t)npts * 4 + (size_t)nways * sizeof(RoadWay);
    if (freeHeap && freeHeap() < need + reserveRoads) { sec = SEC_DONE; return true; }
    rx = (int16_t *)malloc(npts * sizeof(int16_t));
    ry = (int16_t *)malloc(npts * sizeof(int16_t));
    ways = (RoadWay *)malloc(nways * sizeof(RoadWay));
    if (!rx || !ry || !ways) { // roads are optional: skip them rather than fail
      free(rx); free(ry); free(ways); rx = ry = nullptr; ways = nullptr;
      sec = SEC_DONE; // ignore remaining way lines
      return true;
    }
    want = (uint32_t)npts; waysWanted = (uint16_t)nways; got = 0; sec = SEC_WAYS;
    return true;
  }
  case 'A': {   // filled shapes: optional, skipped when memory is short
    long nar = strtol(p, &e, 10);
    long npts = strtol(e, &e, 10);
    if (nar <= 0 || npts <= 0 || ax) return true;
    if (nar > MAX_AREAS) nar = MAX_AREAS;
    if (npts > MAX_AREA_POINTS) npts = MAX_AREA_POINTS;
    size_t need = (size_t)npts * 4 + (size_t)nar * sizeof(AreaPoly);
    if (freeHeap && freeHeap() < need + reserveAreas) { sec = SEC_DONE; return true; }
    ax = (int16_t *)malloc(npts * sizeof(int16_t));
    ay = (int16_t *)malloc(npts * sizeof(int16_t));
    areas = (AreaPoly *)malloc(nar * sizeof(AreaPoly));
    if (!ax || !ay || !areas) {
      free(ax); free(ay); free(areas); ax = ay = nullptr; areas = nullptr;
      sec = SEC_DONE;
      return true;
    }
    want = (uint32_t)npts; areasWanted = (uint16_t)nar; got = 0; sec = SEC_AREAS;
    return true;
  }
  case 'E': sawEnd = true; return true;
  default: return true; // unknown tags are ignored for forward compatibility
  }
}

bool Route::load(NavReadFn fn, void *ctx) {
  clear();
  sec = SEC_HEAD; want = got = 0; waysWanted = 0; areasWanted = 0;
  sawHeader = sawOrigin = sawEnd = false;

  static char line[2600];
  size_t len = 0;
  uint8_t buf[512];
  bool ok = true, overflow = false;
  while (ok) {
    int n = fn(ctx, buf, sizeof(buf));
    if (n < 0) { ok = fail("read error"); break; }
    if (n == 0) break;
    for (int i = 0; i < n && ok; i++) {
      char c = (char)buf[i];
      if (c == '\n') {
        line[len] = 0;
        if (overflow) ok = fail("line too long");
        else if (sec == SEC_DONE) { if (line[0] == 'E') sawEnd = true; }
        else ok = parseLine(line);
        len = 0; overflow = false;
      } else if (len < sizeof(line) - 1) line[len++] = c;
      else overflow = true;
    }
  }
  if (ok && len) { line[len] = 0; if (sec != SEC_DONE) ok = parseLine(line); else if (line[0] == 'E') sawEnd = true; }
  if (!ok) { char keep[48]; strcpy(keep, err); clear(); strcpy(err, keep); return false; }
  if (!sawHeader) { clear(); return fail("empty file"); }
  if (!sawOrigin || np < 2) { clear(); return fail("incomplete route"); }
  if (!sawEnd || sec == SEC_PTS || sec == SEC_STEPS) { clear(); return fail("truncated file"); }
  if (sec == SEC_WAYS || sec == SEC_AREAS) sec = SEC_HEAD; // fewer lines than announced is fine

  // cumulative distance + bbox
  cum[0] = 0;
  minx = maxx = px[0]; miny = maxy = py[0];
  for (uint16_t i = 1; i < np; i++) {
    float dx = px[i] - px[i - 1], dy = py[i] - py[i - 1];
    cum[i] = cum[i - 1] + sqrtf(dx * dx + dy * dy);
    if (px[i] < minx) minx = px[i];
    if (px[i] > maxx) maxx = px[i];
    if (py[i] < miny) miny = py[i];
    if (py[i] > maxy) maxy = py[i];
  }
  total = cum[np - 1];
  for (uint16_t i = 0; i < ns; i++) steps[i].at = cum[steps[i].pt];
  if (duration <= 0) duration = total / 8.0f; // ~29 km/h fallback
  loaded = true;
  return true;
}

// ---------------------------------------------------------------- Navigator
void Navigator::reset() {
  snapped = false; idx = 0; segT = 0;
  x = y = sx = sy = 0; dist = 0;
  progress = 0; remaining = 0;
  nextStep = -1; nextDist = 0;
  offRoute = false; arrived = false;
  rejoinBearing = 0; routeBearing = 0;
  offCount = 0;
}

static inline void segProject(float px_, float py_, float ax, float ay, float bx, float by, float &t, float &d2) {
  float dx = bx - ax, dy = by - ay;
  float l2 = dx * dx + dy * dy;
  t = l2 > 0 ? ((px_ - ax) * dx + (py_ - ay) * dy) / l2 : 0;
  if (t < 0) t = 0; else if (t > 1) t = 1;
  float qx = ax + t * dx - px_, qy = ay + t * dy - py_;
  d2 = qx * qx + qy * qy;
}

void Navigator::update(const Route &r, double lat, double lon) {
  if (!r.loaded || r.np < 2) { reset(); return; }
  r.project(lat, lon, x, y);

  float bestD2 = 1e30f, bestT = 0;
  int best = -1;
  auto scan = [&](int a, int b) {
    if (a < 0) a = 0;
    if (b > r.np - 1) b = r.np - 1;
    for (int i = a; i < b; i++) {
      float t, d2;
      segProject(x, y, r.px[i], r.py[i], r.px[i + 1], r.py[i + 1], t, d2);
      if (d2 < bestD2) { bestD2 = d2; best = i; bestT = t; }
    }
  };
  // Search near the last position first (prevents jumping to a parallel
  // section of a route that loops back on itself), then globally.
  if (snapped) scan((int)idx - 15, (int)idx + 250);
  if (!snapped || bestD2 > 60.0f * 60.0f) {
    float localD2 = bestD2; int localBest = best; float localT = bestT;
    bestD2 = 1e30f; best = -1;
    scan(0, r.np - 1);
    // keep the local match unless the global one is clearly better
    if (snapped && localBest >= 0 && localD2 < bestD2 * 4.0f && localD2 < 150.0f * 150.0f) {
      bestD2 = localD2; best = localBest; bestT = localT;
    }
  }
  if (best < 0) return;

  idx = (uint16_t)best; segT = bestT; snapped = true;
  float ax = r.px[idx], ay = r.py[idx], bx = r.px[idx + 1], by = r.py[idx + 1];
  sx = ax + (bx - ax) * segT; sy = ay + (by - ay) * segT;
  dist = sqrtf(bestD2);
  progress = r.cum[idx] + segT * (r.cum[idx + 1] - r.cum[idx]);
  remaining = r.total - progress;
  if (remaining < 0) remaining = 0;
  routeBearing = navBearingDeg(bx - ax, by - ay);
  rejoinBearing = navBearingDeg(sx - x, sy - y);

  // off-route detection with hysteresis
  if (dist > OFF_ROUTE_M) { if (offCount < 255) offCount++; }
  else if (dist < BACK_ON_M) offCount = 0;
  offRoute = offCount >= OFF_ROUTE_FIXES;

  // arrival (latched until a new route is loaded)
  float endDx = r.px[r.np - 1] - x, endDy = r.py[r.np - 1] - y;
  if (!arrived && ((remaining < ARRIVE_M && dist < 60) || (endDx * endDx + endDy * endDy) < ARRIVE_M * ARRIVE_M))
    arrived = true;

  // next manoeuvre
  nextStep = -1; nextDist = remaining;
  for (uint16_t i = 0; i < r.ns; i++) {
    const NavStep &s = r.steps[i];
    if (s.kind == STEP_DEPART) continue;
    if (s.at > progress + 5.0f) { nextStep = i; nextDist = s.at - progress; break; }
  }
}

float Navigator::etaSeconds(const Route &r) const {
  if (!r.loaded || r.total <= 1) return 0;
  return r.duration * (remaining / r.total);
}
