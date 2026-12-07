#pragma once

// Relay controller for 1-4 channels: relaycore::RelayLogic per channel + driver + persistence + reporting
// (docs/Plan.md 4.1). Channels are 0-based here; users see 1-based relay numbers.
#include <Arduino.h>
#include <relaycore.h>

#include "config.h"

namespace app {

using relaycore::Source;

// Before the config is loaded: on a software restart, drive the relays to the RTC state at once.
void relayEarlyBegin();
// After the config is loaded: power-on states, driver.
void relayBegin();
void relayLoop();
// Re-reads the non-hardware relay settings (auto-off, max on-time, failsafe, power-on).
void relayConfigure();
// Before a restart for a hardware change: the RTC shadow gets the new pins/polarity/count.
void relayPrepareRestart(const Config& next);

uint8_t relayCount();
bool relaySet(uint8_t ch, bool on, Source src);
bool relayToggle(uint8_t ch, Source src);
// seconds 0 = the channel's pulseSeconds
bool relayPulse(uint8_t ch, uint32_t seconds, Source src);
bool relayIsOn(uint8_t ch);
// bit n = relay n+1 on
uint8_t relayMask();
const relaycore::RelayLogic& relayLogic(uint8_t ch);

}  // namespace app
