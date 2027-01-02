#pragma once
// Phone GPS with the screen off (iPhone).
//
// A web page cannot read the GPS while the phone is locked, an app with background
// location can. The free app "Overland GPS Tracker" posts its positions as JSON to any
// http address. This is the receiver: a small non-blocking http server on its own port,
// because the Arduino WebServer waits for the whole body and keeps it in RAM (the app
// can send 100 KB at once after it was offline). Here it is parsed byte by byte.
// Plain BSD sockets, so it also runs on a PC (test/host/test_overland.cpp).
#include <stddef.h>
#include <stdint.h>

#define OVERLAND_PORT 8080

struct OverlandFix {
  double lat = 0, lon = 0;
  float speedMs = -1, course = -1, acc = -1, alt = 0;
  uint32_t epoch = 0;
  bool hasPos = false;
};

// Finds the newest position in {"locations":[GeoJSON features],"current":...,"trip":...}
class OverlandParser {
public:
  void reset() { *this = OverlandParser(); }
  void feed(const char *p, size_t n) { while (n--) put(*p++); }
  bool complete() const { return started && depth == 0 && !bad; }   // a whole JSON object was read
  OverlandFix best;          // valid if best.hasPos
  uint16_t points = 0;       // entries in "locations"

private:
  enum Key : uint8_t { K_OTHER, K_COORDS, K_PROPS, K_LOCATIONS, K_TIME, K_SPEED, K_COURSE, K_ACC, K_ALT };
  static const int MAX_DEPTH = 12;
  void put(char c);
  void push(bool object);
  void pop();
  void scalar(bool quoted);
  static Key keyOf(const char *s);

  Key kind[MAX_DEPTH] = {};    // what the container at this depth is
  bool isObj[MAX_DEPTH] = {};
  int depth = 0;
  Key key = K_OTHER;           // name in front of the current value
  bool started = false, bad = false;
  bool inStr = false, esc = false, wantValue = false;
  char tok[32] = "";
  uint8_t len = 0;
  uint8_t coordIdx = 0;
  OverlandFix cur;             // feature being read
};

void overlandLoop();           // call often; never waits
bool overlandActive();         // a position arrived in the last 10 s
