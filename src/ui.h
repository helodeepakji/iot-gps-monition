#pragma once
#include <Arduino.h>

void uiBegin();                     // init display + frame buffer (call before Wi-Fi)
void uiSplash(const char *line1, const char *line2);
void uiRender();                    // draw the current screen and push it
