#include "relay.h"

#include "hw/led.h"
#include "hw/relay_driver.h"
#include "log.h"
#include "net/mqtt_service.h"
#include "net/pnmt_client.h"
#include "reporter.h"
#include "rtc_state.h"

namespace app {

namespace {

constexpr const char* kStatePath = "/relay.st";  // bit mask, only written with powerOn = last
constexpr uint32_t kPersistDelayMs = 5000;

relaycore::RelayLogic logic[kMaxRelays];
uint8_t count = 1;
bool earlyDriven = false;
RtcRelay early;
bool persistPending = false;
uint32_t persistAtMs = 0;
uint32_t storedMask = 0xFFFF;  // unknown

relaycore::Settings settingsFor(uint8_t ch) {
    const RelayChannel& c = config.relay.channels[ch];
    relaycore::Settings s;
    s.autoOffSeconds = c.autoOffSeconds;
    s.maxOnMinutes = c.maxOnMinutes;
    s.failsafe = config.relay.failsafe;
    s.failsafeMinutes = config.relay.failsafeMinutes;
    return s;
}

RtcRelay hardwareOf(const Config& c, uint8_t mask) {
    RtcRelay r;
    r.onMask = mask;
    r.driver = static_cast<uint8_t>(c.relay.driver);
    r.count = c.relay.count;
    r.pins[0] = c.relay.channels[0].pin;
    r.pins[1] = c.relay.channels[1].pin;
    r.activeLow = c.relay.activeLow;
    return r;
}

hw::RelayHw driverHw(const RtcRelay& r, uint32_t baud) {
    hw::RelayHw h;
    h.type = static_cast<hw::RelayDriverType>(r.driver);
    h.count = r.count;
    h.pins[0] = r.pins[0];
    h.pins[1] = r.pins[1];
    h.activeLow = r.activeLow;
    h.baud = baud;
    return h;
}

bool anyLast() {
    for (uint8_t i = 0; i < count; ++i) {
        if (config.relay.channels[i].powerOn == PowerOn::Last) {
            return true;
        }
    }
    return false;
}

// At least one control channel (MQTT, PNMT) works, or none is configured.
bool controlOk() {
    const bool mqttOn = config.mqtt.enabled && config.mqtt.host[0];
    const bool pnmtOn = config.pnmt.enabled;
    if (!mqttOn && !pnmtOn) {
        return true;
    }
    if (mqttOn && net::mqttConnected()) {
        return true;
    }
    return pnmtOn && net::pnmtHealthy();
}

void changed(uint8_t ch, bool on, Source src) {
    hw::relayDriverWrite(ch, on);
    if (ch == 0) {
        hw::ledSetRelay(on);
    }
    rtcSetRelay(hardwareOf(config, relayMask()));
    if (anyLast()) {
        persistPending = true;
        persistAtMs = millis() + kPersistDelayMs;
    }
    LOGF("[relay] %u %s by %s", ch + 1, on ? "ON" : "OFF", relaycore::sourceName(src));
    reportChange(ch, on, src);
}

}  // namespace

void relayEarlyBegin() {
    if (!rtcRelay(early) || early.driver != static_cast<uint8_t>(RelayDriver::Gpio)) {
        return;  // LC-Tech: the relay MCU keeps its state across ESP resets
    }
    hw::relayDriverBegin(driverHw(early, 0), early.onMask);
    earlyDriven = true;
}

void relayBegin() {
    count = config.relay.count;
    uint32_t stored = 0;
    const bool haveStored = stateRead(kStatePath, stored);
    storedMask = haveStored ? stored : 0xFFFF;
    uint8_t mask = 0;
    RtcRelay rtc;
    if (rtcRelay(rtc)) {
        mask = rtc.onMask;  // software restart: keep the states, no click
    } else {
        for (uint8_t i = 0; i < count; ++i) {
            bool on = false;
            switch (config.relay.channels[i].powerOn) {
                case PowerOn::On: on = true; break;
                case PowerOn::Last: on = haveStored && (stored & (1u << i)); break;
                default: break;
            }
            if (on) {
                mask |= static_cast<uint8_t>(1u << i);
            }
        }
    }
    mask &= static_cast<uint8_t>((1u << count) - 1);
    const RtcRelay want = hardwareOf(config, mask);
    const bool sameHw = earlyDriven && want.driver == early.driver && want.count == early.count &&
                        want.pins[0] == early.pins[0] && want.pins[1] == early.pins[1] &&
                        want.activeLow == early.activeLow;
    if (sameHw) {
        for (uint8_t i = 0; i < count; ++i) {
            hw::relayDriverWrite(i, mask & (1u << i));
        }
    } else {
        if (earlyDriven) {
            for (uint8_t i = 0; i < early.count && i < 2; ++i) {
                pinMode(early.pins[i], INPUT);
            }
        }
        hw::relayDriverBegin(driverHw(want, config.relay.baud), mask);
    }
    const uint32_t now = millis();
    for (uint8_t i = 0; i < kMaxRelays; ++i) {
        logic[i].configure(settingsFor(i));
        logic[i].begin(mask & (1u << i), now);
    }
    hw::ledSetRelay(mask & 1);
    rtcSetRelay(want);
    LOGF("[relay] %u x %s, start mask 0x%x", count, relayDriverName(config.relay.driver), mask);
}

void relayLoop() {
    const bool ok = controlOk();
    const uint32_t now = millis();
    for (uint8_t i = 0; i < count; ++i) {
        const relaycore::Change c = logic[i].tick(now, ok);
        if (c.changed) {
            changed(i, c.on, c.source);
        }
    }
    if (persistPending && static_cast<int32_t>(millis() - persistAtMs) >= 0) {
        persistPending = false;
        const uint32_t m = relayMask();
        if (m != storedMask && stateWrite(kStatePath, m)) {
            storedMask = m;
        }
    }
    hw::relayDriverLoop();
}

void relayConfigure() {
    for (uint8_t i = 0; i < kMaxRelays; ++i) {
        logic[i].configure(settingsFor(i));
    }
    if (anyLast()) {
        persistPending = true;
        persistAtMs = millis();
    }
}

void relayPrepareRestart(const Config& next) {
    rtcSetRelay(hardwareOf(next, relayMask()));
}

uint8_t relayCount() {
    return count;
}

bool relaySet(uint8_t ch, bool on, Source src) {
    if (ch >= count || !logic[ch].set(on, src, millis())) {
        return false;
    }
    changed(ch, on, src);
    return true;
}

bool relayToggle(uint8_t ch, Source src) {
    return ch < count && relaySet(ch, !logic[ch].on(), src);
}

bool relayPulse(uint8_t ch, uint32_t seconds, Source src) {
    if (ch >= count) {
        return false;
    }
    if (seconds == 0) {
        seconds = config.relay.channels[ch].pulseSeconds;
    }
    if (!logic[ch].pulse(seconds, src, millis())) {
        return false;
    }
    changed(ch, true, src);
    return true;
}

bool relayIsOn(uint8_t ch) {
    return ch < count && logic[ch].on();
}

uint8_t relayMask() {
    uint8_t m = 0;
    for (uint8_t i = 0; i < count; ++i) {
        if (logic[i].on()) {
            m |= static_cast<uint8_t>(1u << i);
        }
    }
    return m;
}

const relaycore::RelayLogic& relayLogic(uint8_t ch) {
    return logic[ch < kMaxRelays ? ch : 0];
}

}  // namespace app
