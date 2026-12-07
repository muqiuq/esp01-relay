#pragma once

#include <ArduinoJson.h>

#include "config.h"

namespace app {

// Why the firmware restarts itself; reported as the PNMT BOOT reason after the restart.
enum class RestartReason : uint8_t {
    Software = 4,  // OTA update, WiFi / health watchdog, hardware config change
    Command = 5,   // reboot requested by PNMT, MQTT, the web interface or the CLI
};

// How the UART is used (shared pins on the ESP-01).
enum class SerialUse : uint8_t {
    Full,    // log + CLI
    TxOnly,  // log only: the button sits on GPIO3 (RX)
    Off,     // LC-Tech relay driver or LED on GPIO1 (TX)
};

void setup();
void loop();

// Validates, saves and applies a config document (web PUT /api/config, CLI). Returns 0 on success,
// -1 on success with a restart scheduled (hardware settings), otherwise 400 (invalid) or 500 (save failed).
int updateConfig(JsonVariantConst doc, String& field, String& error);
void scheduleRestart(uint32_t delayMs, RestartReason reason);
void restartNow(RestartReason reason);
// PNMT BOOT REASON of the current boot (pnmt::BootReason values).
uint8_t bootReasonCode();
// Power-on or external reset: RTC memory content is not valid.
bool coldBoot();
SerialUse serialUse();

}  // namespace app
