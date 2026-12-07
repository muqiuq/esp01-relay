#pragma once

// One dispatcher for MQTT (<base>/cmd/<path>, payload = argument), PNMT ("<path> <argument>") and the CLI.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <relaycore.h>

namespace app {

struct CommandResult {
    uint8_t status = 0;  // pnmt::Status values: 0 OK, 1 unknown, 2 invalid argument, 3 failed, 4 busy
    String result = "OK";
    bool restart = false;  // the caller restarts after delivering the result (cmd/reboot)
};

// Paths: cmd/relay, cmd/pulse, cmd/reboot, cmd/identify, cmd/setup-ap, get/state, get/info, ping.
// `src` is reported as the source of a relay change.
CommandResult runCommand(const String& path, const String& arg, relaycore::Source src);

// Splits "<path> <argument>" (PNMT command text).
void splitCommand(const String& text, String& path, String& arg);

// Cuts to at most maxBytes without splitting a UTF-8 character.
String utf8Truncate(const String& s, size_t maxBytes);

// Relay state for get/state, /api/relay and /api/status.
void relayStateFill(JsonObject o);
void relayStateJson(String& out);

}  // namespace app
