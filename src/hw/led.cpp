#include "led.h"

namespace hw {

namespace {

LedSettings settings;
bool started = false;
LedSystem sys = LedSystem::Booting;
bool relayOn = false;
uint32_t identifyUntilMs = 0;
bool level = false;

void write(bool on) {
    if (on != level) {
        level = on;
        digitalWrite(settings.pin, (on != settings.activeLow) ? HIGH : LOW);
    }
}

bool identifying() {
    return identifyUntilMs && static_cast<int32_t>(millis() - identifyUntilMs) < 0;
}

}  // namespace

void ledBegin(const LedSettings& s) {
    settings = s;
    if (!settings.enabled) {
        return;
    }
    started = true;
    level = true;
    write(false);
    pinMode(settings.pin, OUTPUT);
}

void ledLoop() {
    if (!started) {
        return;
    }
    const uint32_t t = millis();
    bool on;
    if (identifying()) {
        on = (t / 100) % 2;  // fast blink
    } else if (sys == LedSystem::SetupAp) {
        const uint32_t p = t % 1200;  // double blink
        on = p < 100 || (p >= 250 && p < 350);
    } else if (sys == LedSystem::NoWifi) {
        on = (t / 250) % 2;  // 2 Hz
    } else if (sys == LedSystem::Booting) {
        on = true;
    } else if (sys == LedSystem::HealthError) {
        on = t % 2000 < 60;  // short flash every 2 s
        if (settings.mirrorRelay && relayOn) {
            on = !on;  // relay on: short dark flash instead
        }
    } else {
        on = settings.mirrorRelay && relayOn;
    }
    write(on);
}

void ledSetSystem(LedSystem s) {
    sys = s;
}

void ledSetRelay(bool on) {
    relayOn = on;
}

void ledSetMirror(bool mirrorRelay) {
    settings.mirrorRelay = mirrorRelay;
}

void ledIdentify(uint32_t ms) {
    identifyUntilMs = millis() + ms;
    if (!identifyUntilMs) {
        identifyUntilMs = 1;
    }
}

const char* ledStateName() {
    if (!started) {
        return "disabled";
    }
    if (identifying()) {
        return "identify";
    }
    switch (sys) {
        case LedSystem::SetupAp: return "setup_ap";
        case LedSystem::NoWifi: return "no_wifi";
        case LedSystem::Booting: return "booting";
        case LedSystem::HealthError: return "health_error";
        default: break;
    }
    if (!settings.mirrorRelay) {
        return "off";
    }
    return relayOn ? "relay_on" : "relay_off";
}

}  // namespace hw
