// Platform-independent relay logic and helpers (unit-tested on the host: pio test -e native).
// No Arduino, no heap: the firmware passes millis() in, the tests a fake clock.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace relaycore {

// Who switched the relay. Order is part of the config format (eventSources bit mask).
enum class Source : uint8_t { Web, Api, Mqtt, Pnmt, Button, Cli, Boot, Timer, Failsafe };
constexpr size_t kSourceCount = 9;
constexpr uint16_t kAllSources = (1u << kSourceCount) - 1;
const char* sourceName(Source s);
bool sourceFromName(const char* name, Source& out);
inline uint16_t sourceBit(Source s) {
    return static_cast<uint16_t>(1u << static_cast<uint8_t>(s));
}

enum class Failsafe : uint8_t { None, Off, On };

struct Settings {
    uint32_t autoOffSeconds = 0;  // every "on" turns off again after N s (0 = never)
    uint32_t maxOnMinutes = 0;    // forced off after N min on (0 = off)
    Failsafe failsafe = Failsafe::None;
    uint32_t failsafeMinutes = 10;
};

struct Change {
    bool changed = false;
    bool on = false;
    Source source = Source::Boot;
};

// State machine for one relay: on/off/toggle/pulse, auto-off, max on-time and failsafe.
// All times in milliseconds from a free-running 32-bit clock (wrap-safe).
class RelayLogic {
public:
    void configure(const Settings& s) { settings_ = s; }
    const Settings& settings() const { return settings_; }

    // Initial state after boot (no change is reported).
    void begin(bool on, uint32_t now);

    // Explicit switching; returns true if the state changed. Any explicit on/off ends a pulse.
    bool set(bool on, Source src, uint32_t now);
    bool toggle(Source src, uint32_t now);
    // On for `seconds` (> 0), then off. Already on: stays on and turns off after `seconds`.
    bool pulse(uint32_t seconds, Source src, uint32_t now);

    // Timers and failsafe. `controlOk`: at least one control channel (MQTT, PNMT) works, or none is
    // configured (then pass true). Returns the change it made, if any.
    Change tick(uint32_t now, bool controlOk);

    bool on() const { return on_; }
    Source lastSource() const { return lastSource_; }
    uint32_t lastChangeMs() const { return lastChangeMs_; }
    // Milliseconds until the automatic off (pulse or auto-off), 0 if none is scheduled.
    uint32_t offInMs(uint32_t now) const;
    bool pulsing() const { return pulse_; }
    uint32_t switches() const { return switches_; }
    // Total on-time in seconds, including the current on period.
    uint32_t onSeconds(uint32_t now) const;
    bool failsafeActive() const { return failsafeActive_; }

private:
    void apply(bool on, Source src, uint32_t now);

    Settings settings_;
    bool on_ = false;
    bool pulse_ = false;
    uint32_t offAtMs_ = 0;
    bool offAtSet_ = false;
    uint32_t onSinceMs_ = 0;
    uint32_t lastChangeMs_ = 0;
    Source lastSource_ = Source::Boot;
    uint32_t switches_ = 0;
    uint64_t onMsTotal_ = 0;
    uint32_t controlOkMs_ = 0;
    bool failsafeActive_ = false;
};

// "on", "off", "toggle" plus 1/0, true/false, ON/OFF/TOGGLE (case-insensitive, spaces trimmed).
enum class Op : uint8_t { Off, On, Toggle };
bool parseOp(const char* s, Op& out);
const char* opName(Op op);

// Relay channel from a command path: "cmd/relay" -> 0, "cmd/relay/2" -> 1 (for prefix "cmd/relay").
// False for other paths or channels outside 1..count.
bool parseChannelPath(const char* path, const char* prefix, uint8_t count, uint8_t& ch);

// Unsigned decimal in [lo, hi], whole string (spaces trimmed). Empty is invalid.
bool parseUint(const char* s, uint32_t lo, uint32_t hi, uint32_t& out);

// Replaces {name} placeholders (names up to 16 chars). `lookup` returns the value or nullptr for unknown
// names, which stay as they are. Writes at most cap-1 bytes plus NUL, never cuts a UTF-8 character.
// Returns the length written.
using Lookup = const char* (*)(const char* name, size_t nameLen, void* ctx);
size_t expandTemplate(const char* tpl, Lookup lookup, void* ctx, char* out, size_t cap);

// Retry delay before retry number `attempt` (1-based): base * 2^(attempt-1), capped at maxSeconds.
uint32_t backoffSeconds(uint32_t baseSeconds, uint32_t maxSeconds, uint32_t attempt);

// Power-cycle trick: `count` is the number of quick power cycles stored so far. Returns the value to
// store for this boot and sets `trigger` (and resets the stored count) when `needed` cycles are reached.
uint8_t powerCycleStep(uint8_t count, uint8_t needed, bool& trigger);

// Length of `s` cut to at most maxBytes without splitting a UTF-8 character.
size_t utf8Cut(const char* s, size_t len, size_t maxBytes);

}  // namespace relaycore
