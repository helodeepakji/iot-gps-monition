#pragma once
#include <Arduino.h>
#include <TinyGPSPlus.h>

// What the GPS module itself is doing (independent of the phone backup)
enum GpsDiag : uint8_t {
  GPS_SILENT = 0,   // no bytes at all: power or TX wire
  GPS_GARBLED,      // bytes, but no valid sentence: wrong baud, loose wire, no common GND
  GPS_SEARCHING,    // module talks correctly but has no satellites: antenna / sky view
  GPS_FIXED
};

struct GpsData {
  bool fix = false;          // valid, recent position (from the module or the phone)
  bool phone = false;        // the current position comes from the phone, not the module
  GpsDiag diag = GPS_SILENT; // state of the module
  float acc = 0;             // phone position accuracy in metres (phone only)
  double lat = 0, lon = 0;
  float speedKmh = 0;        // smoothed, 0 when standing
  float course = 0;          // degrees from GPS (only meaningful when moving)
  bool courseOk = false;     // course is trustworthy (moving fast enough)
  float alt = 0;
  float hdop = 99;
  int sats = 0;
  int inView = 0;
  uint32_t chars = 0;        // bytes received from module
  bool timeOk = false;
  int hour = 0, minute = 0, second = 0;
  int day = 0, month = 0, year = 0;
  uint32_t fixCount = 0;     // increments on every new position
  uint32_t baud = 0;
  uint8_t rateHz = 1;
};

extern GpsData gpsData;

void gpsBegin();          // detect baud, switch module to 38400 baud / 5 Hz
bool gpsPoll();           // read UART; returns true when a new position arrived
const char *gpsDiagText();   // one-line explanation of gpsData.diag
extern bool gpsRawEcho;      // copy the module's raw output to USB serial

// Position from the phone. speedMs / course < 0 = unknown, epoch 0 = unknown.
// Returns false if it was ignored (bad values, too inaccurate, or out of order).
bool gpsPhoneFix(double lat, double lon, float speedMs, float course, float acc, float alt, uint32_t epoch);
