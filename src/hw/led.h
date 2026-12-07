#pragma once

// Single status LED (ESP-01S: blue LED on GPIO2, active low). Patterns by priority, see docs/Plan.md 4.3.
#include <Arduino.h>

namespace hw {

enum class LedSystem : uint8_t { Booting, Ready, NoWifi, SetupAp, HealthError };

struct LedSettings {
    bool enabled = true;
    uint8_t pin = 2;
    bool activeLow = true;
    bool mirrorRelay = true;  // ready: LED shows the relay state, otherwise off
};

void ledBegin(const LedSettings& s);
void ledLoop();
void ledSetSystem(LedSystem s);
void ledSetRelay(bool on);
void ledIdentify(uint32_t ms);
void ledSetMirror(bool mirrorRelay);
// identify | setup_ap | no_wifi | health_error | booting | relay_on | relay_off | off | disabled
const char* ledStateName();

}  // namespace hw
