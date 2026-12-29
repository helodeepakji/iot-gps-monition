#pragma once
#include <Arduino.h>

enum NetMode : uint8_t { NET_CONNECTING = 0, NET_CONNECTED = 1, NET_SETUP_AP = 2, NET_IDLE = 3,
                         NET_DIRECT = 4 };  // own network for the phone, which keeps its mobile data

struct NetStatus {
  NetMode mode = NET_IDLE;
  char ssid[33] = "";      // network we're joined to / trying
  char ip[16] = "";
  int rssi = 0;
  char apSsid[24] = "";
  char apPass[12] = "";
  uint8_t savedCount = 0;
  uint8_t stations = 0;     // phones on the direct link
  bool directAlways = false; // skip saved networks, start the direct link at power-on
  uint32_t lastPhoneMs = 0; // last /api/status request from the phone app
  char message[64] = "";    // last Wi-Fi event, for the UI
};

extern NetStatus netStatus;

void netBegin();
void netLoop();
void netStartSetup();                  // open the setup hotspot + captive portal
void netStartDirect();                 // own network without a gateway (phone keeps mobile data)
void netSetDirectAlways(bool on);
bool netAddWifi(const char *ssid, const char *pass);
void netForgetAll();
bool netPhoneActive();                 // phone app polled us recently
void netPrintIp();                     // "[IP] http://x.x.x.x/" on USB serial
