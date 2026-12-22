// GPS module diagnosis, baud search and phone backup, with the real gps.cpp and
// TinyGPSPlus against a simulated module.
#include <Arduino.h>
#include <cstring>
#include <string>
#include "../../src/gps.h"

static uint32_t clockMs = 1000;
static uint32_t espBaud = 0;
static std::deque<uint8_t> rx;
static std::string tx;

// simulated module
static uint32_t modBaud = 9600;
static bool modOn = true, modFix = false, modUbx = true;
static uint32_t modNext = 0;
static const char *modHdop = "0.9";

UsbSerial Serial;
uint32_t millis() { return clockMs; }

static std::string nmea(const std::string &body) {
  uint8_t c = 0;
  for (char ch : body) c ^= ch;
  char t[8];
  snprintf(t, sizeof(t), "*%02X\r\n", c);
  return "$" + body + t;
}
static void step(uint32_t ms) {
  while (ms--) {
    clockMs++;
    if (!modOn || clockMs < modNext) continue;
    modNext = clockMs + 1000;
    std::string s;
    if (modFix) {
      s = nmea("GPRMC,101500.00,A,2836.7740,N,07713.7700,E,10.0,090.0,221226,,,A") +
          nmea(std::string("GPGGA,101500.00,2836.7740,N,07713.7700,E,1,08,") + modHdop + ",216.0,M,0,M,,");
    } else {
      s = nmea("GPRMC,,V,,,,,,,,,,N") + nmea("GPGGA,,,,,,0,00,99.99,,,,,,") + nmea("GPGSV,1,1,03,02,,,20,05,,,18,12,,,15");
    }
    for (char c : s) rx.push_back(espBaud == modBaud ? (uint8_t)c : (uint8_t)(c * 37 + 0x81));
  }
}
void delay(uint32_t ms) { step(ms); }
void HardwareSerial::updateBaudRate(uint32_t b) { espBaud = b; }
int HardwareSerial::available() { return (int)rx.size(); }
int HardwareSerial::read() { if (rx.empty()) return -1; int c = rx.front(); rx.pop_front(); return c; }
size_t HardwareSerial::write(uint8_t b) {
  tx.push_back((char)b);
  // CFG-PRT with a new baud rate
  static const char hdr[] = "\xB5\x62\x06\x00\x14\x00";
  size_t p = tx.rfind(std::string(hdr, 6));
  if (modUbx && espBaud == modBaud && p != std::string::npos && tx.size() == p + 28) {
    const uint8_t *q = (const uint8_t *)tx.data() + p + 6 + 8;
    modBaud = q[0] | q[1] << 8 | q[2] << 16 | (uint32_t)q[3] << 24;
  }
  return 1;
}

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)
static int run(uint32_t ms) { int n = 0; for (uint32_t i = 0; i < ms; i += 5) { step(5); if (gpsPoll()) n++; } return n; }
static bool near(double a, double b) { return fabs(a - b) < 1e-4; }

int main() {
  // 1. healthy module without satellites, upgraded to 38400
  gpsBegin();
  CHECK(modBaud == 38400);
  run(3000);
  CHECK(gpsData.diag == GPS_SEARCHING); CHECK(!gpsData.fix); CHECK(gpsData.inView == 3);

  // 2. phone takes over; bad positions are refused
  CHECK(!gpsPhoneFix(NAN, 77, 0, 0, 5, 0, 0));
  CHECK(!gpsPhoneFix(0, 0, 0, 0, 5, 0, 0));
  CHECK(!gpsPhoneFix(28.7, 77.3, 0, 0, 1500, 0, 0));      // cell tower accuracy
  run(100); CHECK(!gpsData.fix);
  CHECK(gpsPhoneFix(28.70, 77.30, 10, 45, 6, 210, 1798000000));
  CHECK(run(500) == 1);                                    // reported exactly once
  CHECK(gpsData.fix && gpsData.phone && near(gpsData.lat, 28.70));
  CHECK(near(gpsData.speedKmh, 36)); CHECK(gpsData.courseOk && gpsData.course == 45);
  CHECK(gpsData.timeOk && gpsData.year == 2026);
  CHECK(gpsData.diag == GPS_SEARCHING);                    // module problem still visible
  CHECK(!gpsPhoneFix(28.60, 77.20, 0, 0, 6, 0, 1797999990)); // late, out of order

  // 3. phone stops: position is dropped after the timeout
  run(11000);
  CHECK(!gpsData.fix && !gpsData.phone && gpsData.speedKmh == 0);

  // 4. module gets a good fix: it wins over the phone after a few seconds
  auto both = [](int s, float acc) { int sw = 0; for (int i = 0; i < s; i++) { bool p = gpsData.phone; gpsPhoneFix(28.70, 77.30, 10, 45, acc, 210, 0); run(1000); sw += p != gpsData.phone; } return sw; };
  both(2, 6); CHECK(gpsData.phone);
  modFix = true;
  both(3, 6); CHECK(gpsData.fix && gpsData.phone);          // not on the first weak second
  both(6, 6);
  CHECK(gpsData.fix && !gpsData.phone && near(gpsData.lat, 28.612900)); CHECK(gpsData.diag == GPS_FIXED);
  gpsPhoneFix(28.70, 77.30, 10, 45, 6, 210, 0);
  run(500); CHECK(!gpsData.phone && near(gpsData.lat, 28.612900));

  // 4b. automatic choice while both have a position
  modHdop = "8.0";                                          // weak module (about 40 m), phone 6 m
  both(3, 6); CHECK(!gpsData.phone);
  both(6, 6); CHECK(gpsData.phone && near(gpsData.lat, 28.70));
  modHdop = "4.0"; CHECK(both(30, 6) == 0 && gpsData.phone);   // in between: stays, no flipping
  modHdop = "1.0"; both(9, 6); CHECK(!gpsData.phone && near(gpsData.lat, 28.612900));
  modHdop = "4.0"; CHECK(both(30, 6) == 0 && !gpsData.phone);
  modHdop = "8.0"; CHECK(both(20, 60) == 0 && !gpsData.phone); // phone is worse
  both(9, 6); CHECK(gpsData.phone);
  for (int i = 0; i < 8; i++) { run(1000); CHECK(gpsData.fix); }
  CHECK(!gpsData.phone);                                    // phone page closed: weak module, never without a fix
  modHdop = "0.9"; run(2000);

  // 5. wire comes off, phone fills in
  modOn = false;
  run(12000);
  CHECK(gpsData.diag == GPS_SILENT && !gpsData.fix && gpsData.inView == 0);
  gpsPhoneFix(28.71, 77.31, -1, -1, 12, 0, 0);
  run(100); CHECK(gpsData.phone && gpsData.speedKmh == 0 && !gpsData.courseOk);

  // 6. module comes back at a baud rate the old firmware never tried
  modOn = true; modBaud = 115200; modUbx = false; modFix = false;
  int garbled = 0;
  for (int i = 0; i < 60; i++) { run(1000); if (gpsData.diag == GPS_GARBLED) garbled++; }
  CHECK(garbled > 0);
  CHECK(gpsData.diag == GPS_SEARCHING && gpsData.baud == 115200);

  printf(fails ? "%d FAILED\n" : "gps OK\n", fails);
  return fails != 0;
}
