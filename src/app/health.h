#pragma once

// Health channels (MQTT, PNMT, optional HTTP heartbeat), reboot policy, heap guard and the LED system state.
#include <Arduino.h>

namespace app {

struct HeartbeatStatus {
    bool available = false;  // built with -DRELAY_HTTP_HEARTBEAT
    bool enabled = false;
    bool ok = false;
    uint16_t fails = 0;
    uint32_t lastMs = 0;
    String lastError;
};

void healthBegin();
void healthLoop();
const HeartbeatStatus& heartbeatStatus();
// unavailable | disabled | starting | ok | failed
const char* heartbeatStateName();

}  // namespace app
