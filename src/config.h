#pragma once
// =====================================================================
//  Bike GPS Navigator – hardware & build configuration
//  Board : ESP32-C3 Super Mini
//  GPS   : u-blox NEO-6M V2 (GPS TX -> GPIO5, GPS RX <- GPIO6)
//  LCD   : 1.28" round GC9A01 240x240 (SPI)
// =====================================================================

#define FW_VERSION "2.7.0"

// ---------------- GPS ----------------
#define GPS_RX_PIN 5          // ESP RX  <- GPS TX
#define GPS_TX_PIN 6          // ESP TX  -> GPS RX
#define GPS_FAST_BAUD 38400   // firmware switches the module to this for 5 Hz
#define GPS_DEFAULT_BAUD 9600 // NEO-6M factory default
// Second position source: the phone, sent to /api/gps over Wi-Fi. The device picks the
// better source by itself (chooseSource in gps.cpp). A phone position is dropped when no
// update came for this long, sooner if the module has a fix to use instead.
#define PHONE_GPS_TIMEOUT_MS 10000UL
#define PHONE_GPS_STALE_MS   6000UL
#define GPS_SWITCH_HOLD_MS   5000UL   // the other source must be better for this long

// ---------------- Display (GC9A01) ----------------
#define TFT_SCL 0
#define TFT_SDA 1
#define TFT_DC  2
#define TFT_CS  3
#define TFT_RST 4

// ---------------- Button ----------------
// The Super Mini's on-board BOOT button (GPIO9) is used as the only button.
//   short press  : next screen (Nav -> Overview -> Dashboard -> Connect)
//   hold 1 s     : change map zoom (Auto -> 80 m -> 150 m -> ... )
//   hold 6 s     : start Wi-Fi setup hotspot
#define BUTTON_PIN 9

// ---------------- Battery level (optional) ----------------
// All ADC pins of the Super Mini (GPIO0-4) are used by the display. To show the
// battery %: move the display RST wire from GPIO4 to GPIO10 (set TFT_RST 10),
// connect battery + -> 100k -> GPIO4 -> 100k -> GND, and set BATTERY_PIN 4.
#define BATTERY_PIN     -1        // -1 = not wired, battery % hidden
#define BATTERY_DIVIDER 2.0f      // (R1 + R2) / R2

// ---------------- Wi-Fi ----------------
#define HOSTNAME        "bikegps"     // http://bikegps.local
#define AP_SSID_PREFIX  "BikeGPS-"    // setup hotspot: BikeGPS-XXXX
#define MAX_SAVED_WIFI  3
// Many ESP32-C3 Super Mini boards have a badly tuned antenna and fail to
// associate at full power. 8.5 dBm is plenty for a phone on the handlebar.
#define WIFI_TX_POWER   WIFI_POWER_8_5dBm
// Direct link: with no saved Wi-Fi around, the device makes its own network and the phone
// joins it by itself. While no phone is on it, look for saved networks this often.
#define DIRECT_SCAN_MS  30000UL
#define SETUP_AP_TIMEOUT_MS (5UL * 60UL * 1000UL) // leave setup after 5 min if nobody joined

// ---------------- Route limits (must match web/index.html LIMITS) ----------------
#define MAX_ROUTE_POINTS 1500
#define MAX_ROUTE_STEPS  200
#define MAX_ROAD_POINTS  4500
#define MAX_ROAD_WAYS    1200
#define MAX_AREA_POINTS  3500   // parks, water, buildings (filled shapes)
#define MAX_AREAS        700

#define ROUTE_FILE "/route.txt"
#define ROUTE_TMP  "/route.tmp"
