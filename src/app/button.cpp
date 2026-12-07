#include "button.h"

#include <Arduino.h>

#include "config.h"
#include "log.h"
#include "net/wifi_manager.h"
#include "relay.h"

namespace app {

namespace {

constexpr uint32_t kDebounceMs = 30;
constexpr uint32_t kShortMaxMs = 1500;
constexpr uint32_t kSetupHoldMs = 10000;
constexpr uint32_t kSetupApSeconds = 300;

bool enabled = false;
uint8_t pin = 3;
bool stable = false;  // pressed
bool raw = false;
uint32_t rawChangedMs = 0;
uint32_t pressedMs = 0;
bool holdFired = false;

void onShortPress() {
    switch (config.button.action) {
        case ButtonAction::Toggle: relayToggle(config.button.relay - 1, Source::Button); break;
        case ButtonAction::Pulse: relayPulse(config.button.relay - 1, 0, Source::Button); break;
        default: break;
    }
}

}  // namespace

void buttonBegin() {
    enabled = config.button.enabled;
    pin = config.button.pin;
    if (!enabled) {
        return;
    }
    pinMode(pin, INPUT_PULLUP);
    raw = stable = digitalRead(pin) == LOW;
    // Held at boot (e.g. GPIO0 to GND): wait for a release first.
    holdFired = stable;
    rawChangedMs = millis();
}

void buttonLoop() {
    if (!enabled) {
        return;
    }
    const uint32_t now = millis();
    const bool r = digitalRead(pin) == LOW;
    if (r != raw) {
        raw = r;
        rawChangedMs = now;
    }
    if (raw != stable && now - rawChangedMs >= kDebounceMs) {
        stable = raw;
        if (stable) {
            pressedMs = now;
            holdFired = false;
        } else if (!holdFired && now - pressedMs <= kShortMaxMs) {
            onShortPress();
        }
    }
    if (stable && !holdFired && now - pressedMs >= kSetupHoldMs) {
        holdFired = true;
        LOGF("[button] held 10 s, opening setup AP");
        net::wifiOpenSetupAp(kSetupApSeconds);
    }
}

}  // namespace app
