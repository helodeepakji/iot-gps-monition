#pragma once
// Shared application state (single-threaded: everything runs from loop()).
#include <Arduino.h>
#include "nav.h"

enum View : uint8_t { VIEW_NAV = 0, VIEW_OVERVIEW, VIEW_DASH, VIEW_CONNECT, VIEW_COUNT };

// Fixed zoom levels (metres from rider to screen edge). Index 0 = automatic.
static const uint16_t ZOOM_LEVELS[] = {0, 80, 150, 300, 600, 1200};
static const uint8_t ZOOM_COUNT = sizeof(ZOOM_LEVELS) / sizeof(ZOOM_LEVELS[0]);

// Round display map themes (index stored on the device, picked in the phone app)
enum Theme : uint8_t { THEME_AUTO = 0, THEME_NIGHT, THEME_DAY, THEME_NAVY, THEME_AMOLED, THEME_CONTRAST, THEME_MONO, THEME_COUNT };

#define TRAIL_N 400

struct Trail {
  float lat[TRAIL_N];
  float lon[TRAIL_N];
  uint16_t head = 0, count = 0;
  void add(double la, double lo);
  void clear() { head = count = 0; }
  // i = 0 is the oldest point
  void get(uint16_t i, double &la, double &lo) const {
    uint16_t k = (head + TRAIL_N - count + i) % TRAIL_N;
    la = lat[k]; lo = lon[k];
  }
};

struct TripStats {
  float distM = 0;
  uint32_t movingS = 0;
  float maxKmh = 0;
};

struct AppState {
  uint8_t view = VIEW_NAV;
  uint8_t zoom = 0;          // index into ZOOM_LEVELS
  uint8_t theme = THEME_NIGHT; // round display map theme
  int16_t tzMin = 330;       // local time offset (default IST, phone app updates it)
  float heading = 0;         // smoothed display heading
  bool headingKnown = false;
  double lastLat = 0, lastLon = 0; // last known position (persisted)
  bool hasLast = false;
  char toast[48] = "";
  uint32_t toastUntil = 0;
  uint16_t toastColor = 0;
  uint32_t holdMs = 0;       // button hold duration for on-screen feedback
  int8_t batteryPct = -1;    // -1 = no battery sense wired (BATTERY_PIN)
};

extern Route route;
extern Navigator nav;
extern AppState app;
extern TripStats trip;
extern Trail trail;

void appBegin();                         // load settings + stored route
void appOnFix();                         // call for every new GPS position
void appSetPosition(double lat, double lon); // "I am here" picked on the phone map
void appTick();                          // call every loop
void appToast(const char *msg, uint16_t color565 = 0, uint32_t ms = 3000);
void appSaveUi();
void appResetTrip();
bool appLoadRouteFile(const char *path, char *errOut, size_t errLen); // true = loaded
void appClearRoute();
void appLocalTime(int &h, int &m);       // GPS UTC + timezone
