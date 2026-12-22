// Arduino shim for test_gps.cpp: a fake clock and a fake GPS module on the UART
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <deque>
typedef uint8_t byte;
#define PI 3.1415926535897932384626433832795
#define TWO_PI 6.283185307179586476925286766559
#define radians(d) ((d) * PI / 180.0)
#define degrees(r) ((r) * 180.0 / PI)
#define sq(x) ((x) * (x))
#define SERIAL_8N1 0
uint32_t millis();
void delay(uint32_t ms);

struct HardwareSerial {
  explicit HardwareSerial(int) {}
  void setRxBufferSize(size_t) {}
  void begin(uint32_t baud, int, int, int) { updateBaudRate(baud); }
  void updateBaudRate(uint32_t baud);
  int available();
  int read();
  size_t write(uint8_t b);
  void flush() {}
};
struct UsbSerial {
  void println(const char *) {}
  void printf(const char *, ...) {}
  size_t write(uint8_t) { return 1; }
};
extern UsbSerial Serial;
