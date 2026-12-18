#pragma once
#include <Arduino.h>
#include <TinyGPSPlus.h>

struct GpsData {
  bool fix = false;          // valid, recent position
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
