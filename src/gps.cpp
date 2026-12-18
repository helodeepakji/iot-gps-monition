#include "gps.h"
#include "config.h"

GpsData gpsData;

static HardwareSerial GPS_Serial(1);
static TinyGPSPlus gps;
static TinyGPSCustom gsvInView(gps, "GPGSV", 3);
static uint32_t lastDetectMs = 0;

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
    curBaud = (curBaud == GPS_FAST_BAUD) ? GPS_DEFAULT_BAUD : GPS_FAST_BAUD;
    GPS_Serial.updateBaudRate(curBaud);
    gpsData.baud = 0;
  } else if (gpsData.baud == 0 && millis() - lastPassedMs < 1000 && lastPassed > 0) {
    if (curBaud == GPS_DEFAULT_BAUD) { detectAndConfigure(); curBaud = gpsData.baud ? gpsData.baud : GPS_DEFAULT_BAUD; }
    else { gpsData.baud = curBaud; gpsData.rateHz = 5; ubxConfigureFast(); }
    lastPassedMs = millis();
  }

  if (gsvInView.isUpdated()) gpsData.inView = atoi(gsvInView.value());
  if (gps.satellites.isValid()) gpsData.sats = gps.satellites.value();
  if (gps.hdop.isValid()) gpsData.hdop = gps.hdop.hdop();
  if (gps.altitude.isValid()) gpsData.alt = gps.altitude.meters();
  if (gps.time.isValid() && gps.date.isValid() && gps.date.year() > 2020) {
    gpsData.timeOk = true;
    gpsData.hour = gps.time.hour(); gpsData.minute = gps.time.minute(); gpsData.second = gps.time.second();
    gpsData.day = gps.date.day(); gpsData.month = gps.date.month(); gpsData.year = gps.date.year();
  }

  bool valid = gps.location.isValid() && gps.location.age() < 3000;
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
