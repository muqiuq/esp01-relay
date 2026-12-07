#pragma once

#include <Arduino.h>

namespace net {

enum class WifiState { Idle, Connecting, Connected, AccessPoint };

void wifiBegin();
void wifiLoop();

WifiState wifiState();
// idle | connecting | connected | access_point
const char* wifiStateName();
// Opens the setup AP next to the station connection (power-cycle trick, button, command, web).
void wifiOpenSetupAp(uint32_t seconds);
// True while the setup AP is up (no WiFi configured, connection failed, or opened on demand).
bool wifiSetupApActive();

}  // namespace net
