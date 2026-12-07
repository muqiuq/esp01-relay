#include "commands.h"

#include <ArduinoJson.h>
#include <ESP8266WiFi.h>

#include "config.h"
#include "health.h"
#include "hw/led.h"
#include "net/mqtt_service.h"
#include "net/pnmt_client.h"
#include "net/wifi_manager.h"
#include "relay.h"
#include "version.h"

namespace app {

namespace {

constexpr uint32_t kSetupApSeconds = 300;

CommandResult ok() {
    return CommandResult();
}

CommandResult fail(uint8_t status, const String& message) {
    CommandResult r;
    r.status = status;
    r.result = message;
    return r;
}

CommandResult json(const JsonDocument& doc) {
    CommandResult r;
    r.result = "";
    serializeJson(doc, r.result);
    return r;
}

}  // namespace

String utf8Truncate(const String& s, size_t maxBytes) {
    const size_t n = relaycore::utf8Cut(s.c_str(), s.length(), maxBytes);
    return n == s.length() ? s : s.substring(0, n);
}

void splitCommand(const String& text, String& path, String& arg) {
    String t = text;
    while (t.endsWith("\n") || t.endsWith("\r")) {
        t.remove(t.length() - 1);
    }
    const int space = t.indexOf(' ');
    if (space < 0) {
        path = t;
        arg = "";
    } else {
        path = t.substring(0, space);
        arg = t.substring(space + 1);
    }
    path.trim();
}

void relayStateFill(JsonObject o) {
    const uint32_t now = millis();
    JsonArray a = o["relays"].to<JsonArray>();
    for (uint8_t i = 0; i < relayCount(); ++i) {
        const relaycore::RelayLogic& r = relayLogic(i);
        JsonObject e = a.add<JsonObject>();
        e["relay"] = i + 1;
        e["name"] = config.relay.channels[i].name;
        e["state"] = r.on() ? "on" : "off";
        e["source"] = relaycore::sourceName(r.lastSource());
        e["ago"] = (now - r.lastChangeMs()) / 1000;
        e["offIn"] = (r.offInMs(now) + 999) / 1000;
        e["pulse"] = r.pulsing();
        e["switches"] = r.switches();
        e["onSeconds"] = r.onSeconds(now);
        e["failsafe"] = r.failsafeActive();
    }
}

void relayStateJson(String& out) {
    JsonDocument doc;
    relayStateFill(doc.to<JsonObject>());
    serializeJson(doc, out);
}

CommandResult runCommand(const String& path, const String& arg, relaycore::Source src) {
    uint8_t ch = 0;
    if (path.startsWith("cmd/relay")) {
        if (!relaycore::parseChannelPath(path.c_str(), "cmd/relay", relayCount(), ch)) {
            return fail(2, "no such relay (1-" + String(relayCount()) + ")");
        }
        relaycore::Op op;
        if (!relaycore::parseOp(arg.c_str(), op)) {
            return fail(2, F("usage: cmd/relay[/<n>] on|off|toggle"));
        }
        if (op == relaycore::Op::Toggle) {
            relayToggle(ch, src);
        } else {
            relaySet(ch, op == relaycore::Op::On, src);
        }
        CommandResult r;
        r.result = relayIsOn(ch) ? "ON" : "OFF";
        return r;
    }
    if (path.startsWith("cmd/pulse")) {
        if (!relaycore::parseChannelPath(path.c_str(), "cmd/pulse", relayCount(), ch)) {
            return fail(2, "no such relay (1-" + String(relayCount()) + ")");
        }
        uint32_t seconds = 0;
        String a = arg;
        a.trim();
        if (!a.isEmpty() && !relaycore::parseUint(a.c_str(), 1, 3600, seconds)) {
            return fail(2, F("seconds must be 1-3600"));
        }
        relayPulse(ch, seconds, src);
        return ok();
    }
    if (path == "cmd/reboot") {
        CommandResult r;
        r.restart = true;
        return r;
    }
    if (path == "cmd/identify") {
        uint32_t seconds = 10;
        String a = arg;
        a.trim();
        if (!a.isEmpty() && !relaycore::parseUint(a.c_str(), 1, 300, seconds)) {
            return fail(2, F("seconds must be 1-300"));
        }
        hw::ledIdentify(seconds * 1000UL);
        return ok();
    }
    if (path == "cmd/setup-ap") {
        net::wifiOpenSetupAp(kSetupApSeconds);
        return ok();
    }
    if (path == "get/state") {
        CommandResult r;
        r.result = "";
        relayStateJson(r.result);
        return r;
    }
    if (path == "get/info") {
        JsonDocument doc;
        doc["version"] = FIRMWARE_VERSION;
        doc["uptime"] = millis() / 1000;
        doc["ip"] = WiFi.localIP().toString();
        doc["rssi"] = WiFi.RSSI();
        doc["heap"] = ESP.getFreeHeap();
        doc["mqtt"] = net::mqttStateName();
        doc["pnmt"] = net::pnmtStateName();
        doc["reset"] = ESP.getResetReason();
        return json(doc);
    }
    if (path == "ping") {
        CommandResult r;
        r.result = "pong";
        return r;
    }
    return fail(1, "unknown command " + utf8Truncate(path, 48));
}

}  // namespace app
