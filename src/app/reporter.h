#pragma once

// Reports relay changes (docs/Plan.md section 5): MQTT state / event and PNMT EVENT, each switchable.
#include <stdint.h>
#include <relaycore.h>

namespace app {

// ch: 0-based relay channel
void reportChange(uint8_t ch, bool on, relaycore::Source src);
// Retained MQTT state of every relay now (after a (re)connect), if mqtt.publishState is on.
void reportMqttState();

}  // namespace app
