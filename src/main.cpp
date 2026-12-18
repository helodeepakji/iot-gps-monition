#include <Arduino.h>
#include <TinyGPSPlus.h>
#include <LovyanGFX.hpp>

// ---------------- PIN DEFINITIONS ----------------
// GPS NEO-6M V2 (Crossed: ESP RX <- GPS TX, ESP TX -> GPS RX)
#define GPS_RX_PIN 5
#define GPS_TX_PIN 6
#define GPS_BAUD   9600

// GC9A01 Display Pins
#define TFT_SCL 0
#define TFT_SDA 1
#define TFT_DC  2
#define TFT_CS  3
#define TFT_RST 4

// ---------------- LOVYANGFX CONFIG ----------------
class LGFX : public lgfx::LGFX_Device {
  lgfx::Panel_GC9A01 _panel_instance;
  lgfx::Bus_SPI      _bus_instance;

public:
  LGFX(void) {
    {
      auto cfg = _bus_instance.config();
      cfg.spi_host    = SPI2_HOST;
      cfg.spi_mode    = 0;
      cfg.freq_write  = 40000000;
      cfg.freq_read   = 16000000;
      cfg.spi_3wire   = true;
      cfg.use_lock    = true;
      cfg.dma_channel = SPI_DMA_CH_AUTO;
      cfg.pin_sclk    = TFT_SCL;
      cfg.pin_mosi    = TFT_SDA;
      cfg.pin_miso    = -1;
      cfg.pin_dc      = TFT_DC;
      _bus_instance.config(cfg);
      _panel_instance.setBus(&_bus_instance);
    }
    {
      auto cfg = _panel_instance.config();
      cfg.pin_cs           = TFT_CS;
      cfg.pin_rst          = TFT_RST;
      cfg.pin_busy         = -1;
      cfg.panel_width      = 240;
      cfg.panel_height     = 240;
      cfg.offset_x         = 0;
      cfg.offset_y         = 0;
      cfg.offset_rotation  = 0;
      cfg.dummy_read_pixel = 8;
      cfg.dummy_read_bits  = 1;
      cfg.readable         = false;
      cfg.invert           = true;  // GC9A01 requires invert=true
      cfg.rgb_order        = false;
      cfg.dlen_16bit       = false;
      cfg.bus_shared       = false;
      _panel_instance.config(cfg);
    }
    setPanel(&_panel_instance);
  }
};

LGFX display;
LGFX_Sprite canvas(&display);
TinyGPSPlus gps;
HardwareSerial GPS_Serial(1);

// ---------------- UI COLORS ----------------
#define COL_BG         display.color565(20, 26, 36)
#define COL_PARK       display.color565(34, 72, 54)
#define COL_RIVER      display.color565(32, 68, 110)
#define COL_ROAD       display.color565(56, 66, 82)
#define COL_ROUTE_GLOW display.color565(40, 120, 230)
#define COL_ROUTE_MAIN display.color565(90, 180, 255)
#define COL_BANNER_GRN display.color565(30, 128, 72)
#define COL_BOTTOM_BG  display.color565(18, 22, 30)
#define COL_TEXT_WHITE display.color565(245, 248, 252)
#define COL_TEXT_GRAY  display.color565(160, 175, 195)
#define COL_ARROW_BLUE display.color565(35, 115, 245)

// Draw a rounded navigation arrow marker in the center
void drawNavArrow(int cx, int cy, float angleDeg) {
  float rad = (angleDeg - 90.0f) * DEG_TO_RAD;
  float cosA = cos(rad);
  float sinA = sin(rad);

  auto rotX = [&](float x, float y) { return (int)(cx + x * cosA - y * sinA); };
  auto rotY = [&](float x, float y) { return (int)(cy + x * sinA + y * cosA); };

  // White outer border triangle
  int x1 = rotX(16, 0),   y1 = rotY(16, 0);
  int x2 = rotX(-12, -11), y2 = rotY(-12, -11);
  int x3 = rotX(-7, 0),   y3 = rotY(-7, 0);
  int x4 = rotX(-12, 11),  y4 = rotY(-12, 11);

  canvas.fillTriangle(x1, y1, x2, y2, x3, y3, COL_TEXT_WHITE);
  canvas.fillTriangle(x1, y1, x4, y4, x3, y3, COL_TEXT_WHITE);

  // Inner blue arrow
  int ix1 = rotX(12, 0),  iy1 = rotY(12, 0);
  int ix2 = rotX(-8, -7), iy2 = rotY(-8, -7);
  int ix3 = rotX(-4, 0),  iy3 = rotY(-4, 0);
  int ix4 = rotX(-8, 7),  iy4 = rotY(-8, 7);

  canvas.fillTriangle(ix1, iy1, ix2, iy2, ix3, iy3, COL_ARROW_BLUE);
  canvas.fillTriangle(ix1, iy1, ix4, iy4, ix3, iy3, COL_ARROW_BLUE);
}

// Draw the dark-mode map background
void drawMapBackground() {
  canvas.fillScreen(COL_BG);

  // Park polygon (green area)
  canvas.fillTriangle(20, 145, 115, 95, 145, 125, COL_PARK);
  canvas.fillTriangle(20, 145, 145, 125, 55, 185, COL_PARK);

  // River curve
  for (int i = -4; i <= 4; i++) {
    canvas.drawLine(0, 165 + i, 95, 115 + i, COL_RIVER);
    canvas.drawLine(95, 115 + i, 185, 85 + i, COL_RIVER);
  }

  // City street grid (dark gray lines)
  canvas.drawLine(25, 60, 215, 110, COL_ROAD);
  canvas.drawLine(15, 95, 225, 150, COL_ROAD);
  canvas.drawLine(30, 195, 210, 195, COL_ROAD);
  canvas.drawLine(65, 35, 35, 210, COL_ROAD);
  canvas.drawLine(120, 30, 115, 215, COL_ROAD);
  canvas.drawLine(175, 45, 200, 200, COL_ROAD);

  // Glowing blue navigation route line
  for (int w = -4; w <= 4; w++) {
    uint16_t col = (abs(w) <= 1) ? COL_ROUTE_MAIN : COL_ROUTE_GLOW;
    canvas.drawLine(120 + w, 210, 120 + w, 130, col);
    canvas.drawLine(120 + w, 130, 158 + w, 92, col);
    canvas.drawLine(158 + w, 92, 112 + w, 52, col);
  }
}

void drawUI() {
  drawMapBackground();

  bool hasFix = gps.location.isValid();
  int sats = gps.satellites.isValid() ? gps.satellites.value() : 0;
  float speed = gps.speed.isValid() ? gps.speed.kmph() : 0.0f;
  float heading = gps.course.isValid() ? gps.course.deg() : 0.0f;
  float alt = gps.altitude.isValid() ? gps.altitude.meters() : 0.0f;

  // --- Top Status Icons ---
  canvas.setTextDatum(TC_DATUM);
  canvas.setTextSize(1);
  canvas.setTextColor(hasFix ? COL_ROUTE_MAIN : COL_TEXT_GRAY);
  String fixText = hasFix ? ("3D FIX  " + String(sats) + " SAT") : ("SEARCHING  " + String(sats) + " SAT");
  canvas.drawString(fixText, 120, 12);

  // --- Green Turn-by-Turn Banner ---
  canvas.fillRoundRect(34, 28, 172, 30, 10, COL_BANNER_GRN);
  // Turn arrow icon (simple right-turn)
  canvas.fillRect(48, 38, 4, 13, COL_TEXT_WHITE);
  canvas.fillRect(48, 38, 10, 4, COL_TEXT_WHITE);
  canvas.fillTriangle(57, 34, 64, 40, 57, 46, COL_TEXT_WHITE);

  canvas.setTextDatum(ML_DATUM);
  canvas.setTextColor(COL_TEXT_WHITE);
  canvas.setTextSize(1.5);
  if (hasFix) {
    canvas.drawString("HDG " + String((int)heading) + " deg", 74, 43);
  } else {
    canvas.drawString("Waiting GPS...", 74, 43);
  }

  // --- Center Directional Arrow ---
  drawNavArrow(120, 138, hasFix ? heading : 0.0f);

  // --- Bottom Info Bar ---
  canvas.fillRoundRect(30, 184, 180, 38, 12, COL_BOTTOM_BG);
  canvas.drawRoundRect(30, 184, 180, 38, 12, COL_ROAD);

  canvas.setTextDatum(MC_DATUM);
  canvas.setTextColor(COL_TEXT_WHITE);
  canvas.setTextSize(1);
  String line1 = String(speed, 1) + " km/h  |  ALT " + String((int)alt) + "m";
  canvas.drawString(line1, 120, 197);

  canvas.setTextColor(COL_TEXT_GRAY);
  String line2 = hasFix
    ? (String(gps.location.lat(), 4) + ", " + String(gps.location.lng(), 4))
    : "LAT --.----  LON --.----";
  canvas.drawString(line2, 120, 211);

  // Push sprite to screen
  canvas.pushSprite(0, 0);
}

void setup() {
  Serial.begin(115200);
  GPS_Serial.begin(GPS_BAUD, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);

  display.init();
  display.setRotation(0);
  display.setBrightness(255);

  canvas.setColorDepth(16);
  canvas.createSprite(240, 240);
  canvas.setTextWrap(false);

  drawUI();
}

unsigned long lastUpdate = 0;

void loop() {
  while (GPS_Serial.available() > 0) {
    gps.encode(GPS_Serial.read());
  }

  if (millis() - lastUpdate >= 250) {
    lastUpdate = millis();
    drawUI();
  }
}