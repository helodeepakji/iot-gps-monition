#include "gps.h"
#include "config.h"
#include <math.h>
#include <time.h>

GpsData gpsData;

static HardwareSerial GPS_Serial(1);
static TinyGPSPlus gps;
static TinyGPSCustom gsvInView(gps, "GPGSV", 3);
static uint32_t lastDetectMs = 0;
static uint32_t lastByteMs = 0;       // last byte of any kind from the module
bool gpsRawEcho = false;

// Speeds tried in turn while the module can't be understood
static const uint32_t BAUDS[] = {GPS_DEFAULT_BAUD, GPS_FAST_BAUD, 115200, 57600, 19200, 4800};
static const uint8_t BAUD_COUNT = sizeof(BAUDS) / sizeof(BAUDS[0]);

// ---------------- phone backup position ----------------
static struct {
  double lat, lon;
  float speedMs, course, acc, alt;
  uint32_t epoch;
  uint32_t ms;       // when it arrived
  bool have, isNew;
} phone;

bool gpsPhoneFix(double lat, double lon, float speedMs, float course, float acc, float alt, uint32_t epoch) {
  if (!(fabs(lat) <= 90.0) || !(fabs(lon) <= 180.0) || (lat == 0 && lon == 0)) return false; // also rejects NaN
  if (!(acc >= 0) || acc > 100.0f) return false;    // cell-tower / IP position: useless for turns
  bool recent = phone.have && millis() - phone.ms < PHONE_GPS_TIMEOUT_MS;
  // logger apps resend queued old points after a connection loss
  if (recent && epoch && phone.epoch && epoch < phone.epoch) return false;
  phone.lat = lat; phone.lon = lon;
  phone.speedMs = speedMs; phone.course = course; phone.acc = acc; phone.alt = alt;
  phone.epoch = epoch;
  phone.ms = millis();
  phone.have = phone.isNew = true;
  return true;
}

// Automatic choice between the module and the phone. true = phone.
// Lost source: change at once. Both working: the module is preferred, the phone takes
// over while the module is weak (few satellites, tall buildings) and the phone is clearly
// better. The hold time and the gap between the limits stop it from flipping back and forth.
static bool chooseSource(bool moduleOk, bool onPhone, uint32_t now) {
  static uint32_t betterSince = 0;                  // the other source has been better since (0 = no)
  uint32_t age = now - phone.ms;
  bool phoneOk = phone.have && age < (moduleOk ? PHONE_GPS_STALE_MS : PHONE_GPS_TIMEOUT_MS);
  if (!moduleOk || !phoneOk) { betterSince = 0; return phoneOk; }
  float modAcc = gps.hdop.isValid() ? gps.hdop.hdop() * 5.0f : 100.0f;   // rough metres
  bool other = onPhone ? modAcc <= 15.0f || modAcc < phone.acc
                       : modAcc > 25.0f && phone.acc < modAcc * 0.6f;
  if (!other) { betterSince = 0; return onPhone; }
  if (!betterSince) betterSince = now ? now : 1;
  if (now - betterSince < GPS_SWITCH_HOLD_MS) return onPhone;
  betterSince = 0;
  return !onPhone;
}

static void timeFromEpoch(uint32_t epoch) {
  time_t t = epoch;
  struct tm tmv;
  if (!gmtime_r(&t, &tmv) || tmv.tm_year + 1900 <= 2020) return;
  gpsData.timeOk = true;
  gpsData.hour = tmv.tm_hour; gpsData.minute = tmv.tm_min; gpsData.second = tmv.tm_sec;
  gpsData.day = tmv.tm_mday; gpsData.month = tmv.tm_mon + 1; gpsData.year = tmv.tm_year + 1900;
}

const char *gpsDiagText() {
  switch (gpsData.diag) {
    case GPS_SILENT:    return "no data from module: check VCC, GND and GPS TX -> GPIO5";
    case GPS_GARBLED:   return "unreadable data: check GND and the GPS TX wire, trying other baud rates";
    case GPS_SEARCHING: return "module works, no satellite fix: check antenna plug, go outdoors";
    default:            return "fix";
  }
}

// ---------------- u-blox UBX helpers ----------------
static void ubxSend(uint8_t cls, uint8_t id, const uint8_t *payload, uint16_t len) {
  uint8_t ckA = 0, ckB = 0;
  uint8_t hdr[4] = {cls, id, (uint8_t)(len & 0xFF), (uint8_t)(len >> 8)};
  GPS_Serial.write(0xB5);
  GPS_Serial.write(0x62);
  for (uint8_t b : hdr) { GPS_Serial.write(b); ckA += b; ckB += ckA; }
  for (uint16_t i = 0; i < len; i++) { GPS_Serial.write(payload[i]); ckA += payload[i]; ckB += ckA; }
  GPS_Serial.write(ckA);
  GPS_Serial.write(ckB);
  GPS_Serial.flush();
  delay(30);
}

static void ubxSetMsgRate(uint8_t nmeaId, uint8_t rate) {
  uint8_t p[3] = {0xF0, nmeaId, rate}; // CFG-MSG for current port
  ubxSend(0x06, 0x01, p, sizeof(p));
}

static void ubxSetBaud(uint32_t baud) {
  uint8_t p[20] = {0};
  p[0] = 1;                                  // UART1
  p[4] = 0xD0; p[5] = 0x08;                  // 8N1
  p[8] = baud & 0xFF; p[9] = (baud >> 8) & 0xFF; p[10] = (baud >> 16) & 0xFF; p[11] = baud >> 24;
  p[12] = 0x03;                              // in: UBX + NMEA
  p[14] = 0x03;                              // out: UBX + NMEA
  ubxSend(0x06, 0x00, p, sizeof(p));
}

static void ubxConfigureFast() {
  // keep only GGA + RMC each epoch, GSV once a second (for "satellites in view")
  ubxSetMsgRate(0x01, 0); // GLL
  ubxSetMsgRate(0x02, 0); // GSA
  ubxSetMsgRate(0x05, 0); // VTG
  ubxSetMsgRate(0x03, 5); // GSV every 5th epoch
  ubxSetMsgRate(0x00, 1); // GGA
  ubxSetMsgRate(0x04, 1); // RMC
  // 5 Hz navigation rate
  uint8_t rate[6] = {200, 0, 1, 0, 1, 0};
  ubxSend(0x06, 0x08, rate, sizeof(rate));
  // dynamic model: automotive (better for vehicles than "portable")
  uint8_t nav5[36] = {0};
  nav5[0] = 0x01;  // mask: apply dynModel only
  nav5[2] = 4;     // automotive
  ubxSend(0x06, 0x24, nav5, sizeof(nav5));
}

// Returns true if valid NMEA sentences arrive at this baud within ms.
static bool probeBaud(uint32_t baud, uint32_t ms) {
  GPS_Serial.updateBaudRate(baud);
  delay(20);
  while (GPS_Serial.available()) GPS_Serial.read();
  TinyGPSPlus probe;
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    while (GPS_Serial.available()) {
      char c = GPS_Serial.read();
      probe.encode(c);
      gpsData.chars++;
      lastByteMs = millis();
    }
    if (probe.passedChecksum() >= 2) return true;
    delay(2);
  }
  return false;
}

static void detectAndConfigure() {
  lastDetectMs = millis();
  if (probeBaud(GPS_FAST_BAUD, 1200)) {
    ubxConfigureFast();
    gpsData.baud = GPS_FAST_BAUD; gpsData.rateHz = 5;
    Serial.println("[GPS] found at 38400 baud, 5 Hz");
    return;
  }
  if (probeBaud(GPS_DEFAULT_BAUD, 1600)) {
    ubxSetBaud(GPS_FAST_BAUD);
    delay(80);
    if (probeBaud(GPS_FAST_BAUD, 1500)) {
      ubxConfigureFast();
      gpsData.baud = GPS_FAST_BAUD; gpsData.rateHz = 5;
      Serial.println("[GPS] switched to 38400 baud, 5 Hz");
      return;
    }
    GPS_Serial.updateBaudRate(GPS_DEFAULT_BAUD);
    gpsData.baud = GPS_DEFAULT_BAUD; gpsData.rateHz = 1;
    Serial.println("[GPS] staying at 9600 baud, 1 Hz");
    return;
  }
  GPS_Serial.updateBaudRate(GPS_DEFAULT_BAUD);
  gpsData.baud = 0; gpsData.rateHz = 1;
  Serial.println("[GPS] no data from module (check wiring: GPS TX -> GPIO5)");
}

void gpsBegin() {
  GPS_Serial.setRxBufferSize(2048); // must be set before begin()
  GPS_Serial.begin(GPS_DEFAULT_BAUD, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
  detectAndConfigure();
}

bool gpsPoll() {
  bool newPos = false;
  while (GPS_Serial.available()) {
    char c = GPS_Serial.read();
    gpsData.chars++;
    lastByteMs = millis();
    if (gpsRawEcho) Serial.write(c);
    if (gps.encode(c) && gps.location.isUpdated()) newPos = true;
  }

  // No valid NMEA for a while (module unplugged, reset to 9600, ...): alternate
  // the UART baud without blocking. Once sentences arrive at 9600 again, run
  // the (short, blocking) upgrade to 38400 / 5 Hz.
  static uint32_t lastPassed = 0, lastPassedMs = 0, curBaud = 0;
  if (!curBaud) { curBaud = gpsData.baud ? gpsData.baud : GPS_DEFAULT_BAUD; lastPassedMs = lastDetectMs = millis(); }
  if (gps.passedChecksum() != lastPassed) { lastPassed = gps.passedChecksum(); lastPassedMs = millis(); }
  if (millis() - lastPassedMs > 4000 && millis() - lastDetectMs > 4000) {
    lastDetectMs = millis();
    uint8_t i = 0;
    while (i < BAUD_COUNT && BAUDS[i] != curBaud) i++;
    curBaud = BAUDS[(i + 1) % BAUD_COUNT];
    GPS_Serial.updateBaudRate(curBaud);
    gpsData.baud = 0;
  } else if (gpsData.baud == 0 && millis() - lastPassedMs < 1000 && lastPassed > 0) {
    if (curBaud == GPS_DEFAULT_BAUD) { detectAndConfigure(); curBaud = gpsData.baud ? gpsData.baud : GPS_DEFAULT_BAUD; }
    else {
      gpsData.baud = curBaud; gpsData.rateHz = 1;
      if (curBaud >= 19200) { ubxConfigureFast(); gpsData.rateHz = 5; } // 4800 is too slow for 5 Hz
      Serial.printf("[GPS] found at %lu baud\n", (unsigned long)curBaud);
    }
    lastPassedMs = millis();
  }

  if (gsvInView.isUpdated()) gpsData.inView = atoi(gsvInView.value());
  if (gps.satellites.isValid()) gpsData.sats = gps.satellites.value();
  if (gps.hdop.isValid()) gpsData.hdop = gps.hdop.hdop();
  if (gps.altitude.isValid()) gpsData.alt = gps.altitude.meters();
  // before the first fix the module sends empty times that parse as year 2000
  bool moduleTime = gps.time.isValid() && gps.time.age() < 3000 && gps.date.isValid() && gps.date.year() > 2020;
  if (moduleTime) {
    gpsData.timeOk = true;
    gpsData.hour = gps.time.hour(); gpsData.minute = gps.time.minute(); gpsData.second = gps.time.second();
    gpsData.day = gps.date.day(); gpsData.month = gps.date.month(); gpsData.year = gps.date.year();
  }

  bool valid = gps.location.isValid() && gps.location.age() < 3000;
  uint32_t now = millis();
  bool talking = lastPassed > 0 && now - lastPassedMs < 5000;
  bool bytes = gpsData.chars > 0 && now - lastByteMs < 5000;
  gpsData.diag = valid ? GPS_FIXED : talking ? GPS_SEARCHING : bytes ? GPS_GARBLED : GPS_SILENT;
  if (!talking) gpsData.sats = gpsData.inView = 0;

  bool wasPhone = gpsData.phone;
  gpsData.phone = chooseSource(valid, wasPhone, now);
  if (gpsData.phone) {
    gpsData.fix = true;
    if (!phone.isNew && wasPhone) return false;
    phone.isNew = false;
    gpsData.lat = phone.lat; gpsData.lon = phone.lon;
    gpsData.acc = phone.acc;
    gpsData.hdop = phone.acc / 5.0f;                  // rough equivalent, used by the trip counter
    gpsData.alt = phone.alt;
    float kmh = phone.speedMs > 0 ? phone.speedMs * 3.6f : 0;
    gpsData.speedKmh = kmh < 1.5f ? 0 : kmh;          // phones already smooth their speed
    gpsData.courseOk = phone.course >= 0 && kmh > 5.0f;
    if (gpsData.courseOk) gpsData.course = phone.course;
    if (phone.epoch && !moduleTime) timeFromEpoch(phone.epoch);
    gpsData.fixCount++;
    return true;
  }

  gpsData.fix = valid;
  if (!valid) { gpsData.speedKmh = 0; gpsData.courseOk = false; }

  if (newPos && valid) {
    gpsData.lat = gps.location.lat();
    gpsData.lon = gps.location.lng();
    float raw = gps.speed.isValid() ? gps.speed.kmph() : 0;
    gpsData.speedKmh = gpsData.speedKmh * 0.6f + raw * 0.4f;
    if (gpsData.speedKmh < 1.5f) gpsData.speedKmh = 0;
    // NEO-6M course is noise below ~5 km/h
    if (gps.course.isValid() && raw > 5.0f) {
      gpsData.course = gps.course.deg();
      gpsData.courseOk = true;
    } else {
      gpsData.courseOk = false;
    }
    gpsData.fixCount++;
    return true;
  }
  return false;
}
