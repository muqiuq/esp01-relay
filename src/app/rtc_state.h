#pragma once

// State in RTC user memory: survives software restarts, watchdog resets and crashes, not power loss.
// Layout (4-byte blocks): 0-3 this module, 4-63 PNMT command table (pnmt_client.cpp).
// Blocks 64-95 belong to the OTA bootloader (eboot command), so they are never used.
#include <Arduino.h>

namespace app {

constexpr uint32_t kRtcPnmtOffset = 4;   // first block of the PNMT table
constexpr uint32_t kRtcPnmtBlocks = 60;  // blocks 4..63

struct RtcRelay {
    uint8_t onMask = 0;  // bit n = relay n+1 on
    uint8_t driver = 0;
    uint8_t count = 1;
    uint8_t pins[2] = {0, 2};  // GPIO driver
    bool activeLow = true;
};

// `coldBoot`: power-on or external reset, the RTC content is garbage and gets cleared.
void rtcBegin(bool coldBoot);
// Relay state and hardware of the previous run, false if unknown.
bool rtcRelay(RtcRelay& out);
void rtcSetRelay(const RtcRelay& r);
uint32_t rtcTakeRestartMarker();
void rtcSetRestartMarker(uint32_t marker);

}  // namespace app
