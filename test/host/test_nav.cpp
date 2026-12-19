// Host unit test for the route parser + navigation engine (src/nav.cpp).
//   node test/host/encode_test.js        (writes sample_route.txt)
//   g++ -std=c++17 -O1 -Isrc -Itest/host/stubs test/host/test_nav.cpp src/nav.cpp -o /tmp/test_nav && /tmp/test_nav
#include "nav.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

struct Mem { const char *p; size_t n, off; };
static int memRead(void *ctx, uint8_t *buf, int n) {
  Mem *m = (Mem *)ctx;
  size_t k = m->n - m->off < (size_t)n ? m->n - m->off : (size_t)n;
  memcpy(buf, m->p + m->off, k); m->off += k;
  return (int)k;
}
static bool loadStr(Route &r, const std::string &s) { Mem m{s.data(), s.size(), 0}; return r.load(memRead, &m); }
static std::string readFile(const char *path) {
  FILE *f = fopen(path, "rb"); assert(f);
  std::string s; char b[4096]; size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
  fclose(f); return s;
}
// point at distance d along the route (metres), offset sideways by 'side' metres
static void along(const Route &r, float d, float side, double &lat, double &lon) {
  int i = 0;
  while (i < r.np - 2 && r.cum[i + 1] < d) i++;
  float seg = r.cum[i + 1] - r.cum[i], t = seg > 0 ? (d - r.cum[i]) / seg : 0;
  float dx = r.px[i + 1] - r.px[i], dy = r.py[i + 1] - r.py[i], L = std::sqrt(dx * dx + dy * dy);
  float x = r.px[i] + dx * t + (-dy / L) * side, y = r.py[i] + dy * t + (dx / L) * side;
  r.unproject(x, y, lat, lon);
}
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

int main(int argc, char **argv) {
  std::string txt = readFile("test/host/sample_route.txt");
  Route r;
  CHECK(loadStr(r, txt));
  CHECK(r.loaded && r.np == 6 && r.ns == 5 && r.nw == 31);
  {  // river + parks / water / buildings
    bool river = false; int kinds[3] = {0, 0, 0};
    for (int i = 0; i < r.nw; i++) river |= r.ways[i].cls == 3;
    for (int i = 0; i < r.na; i++) kinds[r.areas[i].kind]++;
    CHECK(river && r.na == 358 && kinds[AREA_WATER] == 1 && kinds[AREA_GREEN] == 1 && kinds[AREA_BUILDING] == 356);
    const AreaPoly &lake = r.areas[1];
    CHECK(lake.kind == AREA_WATER && lake.len >= 8 && lake.maxx - lake.minx > 120 && lake.maxx - lake.minx < 150);
    // low memory: parks/buildings are skipped, the route itself still loads
    Route low;
    low.freeHeap = []() -> size_t { return 30000; };
    CHECK(loadStr(low, txt) && low.loaded && low.na == 0 && low.nw == 31);
  }
  CHECK(std::fabs(r.total - 2004) < 5);            // 600+400+354+350+300
  CHECK(strcmp(r.destName, "Cafe Coffee Day, Connaught Place") == 0);
  CHECK(r.steps[1].angle == 90 && std::fabs(r.steps[1].at - 600) < 1);
  CHECK(r.steps[2].kind == STEP_ROUNDABOUT && r.steps[2].exitNo == 2);
  CHECK(r.steps[3].name[0] == 0);

  Navigator n;
  double la, lo;
  // 1) start: next manoeuvre is the right turn 600 m ahead
  along(r, 50, 3, la, lo); n.update(r, la, lo);
  CHECK(n.snapped && !n.offRoute && !n.arrived);
  CHECK(n.nextStep == 1 && std::fabs(n.nextDist - 550) < 3);
  CHECK(std::fabs(n.remaining - (r.total - 50)) < 3);
  CHECK(std::fabs(n.routeBearing - 0) < 1);
  // 2) after the turn, heading east: next is the roundabout
  along(r, 700, -4, la, lo); n.update(r, la, lo);
  CHECK(n.nextStep == 2 && std::fabs(n.nextDist - 300) < 3 && std::fabs(n.routeBearing - 90) < 1);
  // ETA scales with remaining distance
  CHECK(std::fabs(n.etaSeconds(r) - 300.0f * n.remaining / r.total) < 0.5f);
  // 3) off route: 3 bad fixes are tolerated, the 4th flags it
  for (int k = 0; k < 3; k++) { along(r, 720, 80, la, lo); n.update(r, la, lo); CHECK(!n.offRoute); }
  along(r, 720, 80, la, lo); n.update(r, la, lo);
  CHECK(n.offRoute && n.dist > 70);
  // rejoin bearing points back towards the route (south, since we're 80 m north of an eastbound leg)
  CHECK(std::fabs(n.rejoinBearing - 180) < 5);
  // 4) back on route clears it
  along(r, 760, 2, la, lo); n.update(r, la, lo);
  CHECK(!n.offRoute);
  // 5) last leg: next is the arrival
  along(r, 1900, 0, la, lo); n.update(r, la, lo);
  CHECK(n.nextStep == 4 && r.steps[4].kind == STEP_ARRIVE);
  // 6) arrival latches
  along(r, r.total - 10, 0, la, lo); n.update(r, la, lo);
  CHECK(n.arrived);
  // 7) a fresh navigator (e.g. after reboot) snaps globally in the middle of the route
  Navigator n2;
  along(r, 1200, 5, la, lo); n2.update(r, la, lo);
  CHECK(n2.snapped && std::fabs(n2.progress - 1200) < 6);

  // ---- robustness ----
  Route bad;
  CHECK(!loadStr(bad, "hello\n") && !bad.loaded);
  CHECK(!loadStr(bad, txt.substr(0, txt.size() / 3)));           // truncated upload
  CHECK(strcmp(bad.error(), "truncated file") == 0);
  CHECK(!loadStr(bad, "BGR1\nO 28.6 77.2\nP 999999\n"));          // over the limit
  CHECK(!loadStr(bad, "BGR1\nO 28.6 77.2\nP 2\n0 0\n10 0\nS 1\n7 0 0 0 x\nE\n")); // step index out of range
  std::string noRoads = "BGR1\nO 28.6 77.2\nP 3\n0 0\n0 100\n100 100\nS 0\nE\n";
  CHECK(loadStr(bad, noRoads) && bad.nw == 0 && bad.ns == 0 && std::fabs(bad.total - 200) < 0.1);
  Navigator n3; bad.unproject(50, 101, la, lo); n3.update(bad, la, lo);
  CHECK(n3.nextStep == -1 && std::fabs(n3.remaining - 50) < 1.5);

  // optional: package produced by the phone app test (webapp_test.js)
  if (argc > 1) {
    Route w;
    CHECK(loadStr(w, readFile(argv[1])));
    CHECK(w.ns == 4 && w.nw == 2 && strcmp(w.destName, "India Gate") == 0);
    Navigator nw; w.unproject(w.px[0], w.py[0] + 20, la, lo); nw.update(w, la, lo);
    CHECK(nw.nextStep == 1 && w.steps[1].angle == 90);
  }
  printf("nav OK: %u pts, %u steps, %u road ways, total %.0f m\n", r.np, r.ns, r.nw, r.total);
  return 0;
}
