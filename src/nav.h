#pragma once
// Route storage + turn-by-turn navigation engine.
// Pure C++ (no Arduino dependency) so it can be unit-tested on a PC:
//   g++ -std=c++17 -Isrc test/host/test_nav.cpp src/nav.cpp
#include <stdint.h>
#include <stddef.h>

// Local flat projection used by BOTH the phone app and the device.
// x = metres east of origin, y = metres north of origin.
#define NAV_M_PER_DEG_LAT 110574.0
#define NAV_M_PER_DEG_LON 111320.0

enum StepKind : uint8_t { STEP_TURN = 0, STEP_ROUNDABOUT = 1, STEP_ARRIVE = 2, STEP_DEPART = 3 };

struct NavStep {
  uint16_t pt;      // index into route points where the manoeuvre happens
  int16_t angle;    // -180..180, 0 = straight, +90 = right, -90 = left
  uint8_t kind;     // StepKind
  uint8_t exitNo;   // roundabout exit number (0 = unknown)
  float at;         // distance from route start (m)
  char name[28];    // ASCII street name (may be empty)
};

struct RoadWay {
  uint16_t start;   // first point in road arrays
  uint8_t len;      // number of points
  uint8_t cls;      // 0 = major, 1 = medium, 2 = minor road, 3 = river/canal, 4 = stream
  int16_t minx, miny, maxx, maxy; // bbox in road units (2 m)
};

enum AreaKind : uint8_t { AREA_WATER = 0, AREA_GREEN = 1, AREA_BUILDING = 2 };

struct AreaPoly {
  uint16_t start;   // first point in area arrays
  uint8_t len;      // number of points (closed ring, last joins first)
  uint8_t kind;     // AreaKind
  int16_t minx, miny, maxx, maxy; // bbox in metres
};

// Read callback: fill up to n bytes, return count (0 = EOF, <0 = error)
typedef int (*NavReadFn)(void *ctx, uint8_t *buf, int n);

class Route {
public:
  Route();
  ~Route();
  void clear();
  bool load(NavReadFn fn, void *ctx);      // parse a BGR1 text package
  const char *error() const { return err; }

  void project(double lat, double lon, float &x, float &y) const;
  void unproject(float x, float y, double &lat, double &lon) const;

  bool loaded;
  uint32_t id;
  double lat0, lon0, kx, ky;
  double destLat, destLon;
  char destName[40];
  char profile[12];
  float total;      // metres (computed from geometry)
  float duration;   // seconds (from router)

  uint16_t np;      // route points
  float *px, *py, *cum;
  float minx, miny, maxx, maxy;

  uint16_t ns;      // steps
  NavStep *steps;

  uint16_t nr;      // road points (2 m units)
  int16_t *rx, *ry;
  uint16_t nw;      // road ways
  RoadWay *ways;

  uint16_t nap;     // area points (metres)
  int16_t *ax, *ay;
  uint16_t na;      // areas
  AreaPoly *areas;

  // optional: returns the largest free heap block; streets and areas are skipped
  // if they would leave less than the reserve (Wi-Fi and HTTPS need it). nullptr = no check (PC tests).
  size_t (*freeHeap)() = nullptr;
  size_t reserveRoads = 20000, reserveAreas = 45000; // bytes to leave free

private:
  bool parseLine(char *line);
  bool fail(const char *m);
  enum Sec { SEC_HEAD, SEC_PTS, SEC_STEPS, SEC_WAYS, SEC_AREAS, SEC_DONE } sec;
  uint32_t want, got;
  uint16_t waysWanted, areasWanted;
  bool sawHeader, sawOrigin, sawEnd;
  char err[48];
};

class Navigator {
public:
  Navigator() { reset(); }
  void reset();
  // Call on every new GPS fix.
  void update(const Route &r, double lat, double lon);

  bool snapped;       // we have a position on the route
  uint16_t idx;       // segment index (idx -> idx+1)
  float segT;         // 0..1 along that segment
  float x, y;         // rider position (route metres)
  float sx, sy;       // snapped point on route
  float dist;         // distance rider -> route (m)
  float progress;     // metres travelled along route
  float remaining;    // metres to destination
  int nextStep;       // index into route.steps or -1
  float nextDist;     // metres to next manoeuvre
  bool offRoute;
  bool arrived;
  float rejoinBearing; // degrees from north towards the nearest route point
  float routeBearing;  // direction of the route at the snapped point
  float etaSeconds(const Route &r) const;

private:
  uint8_t offCount;
};

float navBearingDeg(float dx, float dy);           // 0 = north, 90 = east
double navHaversine(double lat1, double lon1, double lat2, double lon2);
