#include "cli.h"

#ifndef RELAY_NO_CLI

#include <Arduino.h>
#include <ArduinoJson.h>
#include <ESP8266WiFi.h>

#include "app.h"
#include "commands.h"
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

constexpr size_t kMaxLine = 400;
String line;
bool lastWasCr = false;
bool active = false;

void prompt() {
    Serial.print(F("> "));
}

String nextWord(String& rest) {
    rest.trim();
    const int sp = rest.indexOf(' ');
    String w = sp < 0 ? rest : rest.substring(0, sp);
    rest = sp < 0 ? String() : rest.substring(sp + 1);
    rest.trim();
    return w;
}

// Resolves "mqtt.host" or "pnmt.eventSources[0]" inside a document.
JsonVariant resolve(JsonVariant root, const String& path) {
    JsonVariant v = root;
    int start = 0;
    while (start < static_cast<int>(path.length())) {
        int end = path.indexOf('.', start);
        if (end < 0) {
            end = path.length();
        }
        String seg = path.substring(start, end);
        int index = -1;
        const int br = seg.indexOf('[');
        if (br >= 0 && seg.endsWith("]")) {
            index = seg.substring(br + 1, seg.length() - 1).toInt();
            seg = seg.substring(0, br);
        }
        if (!seg.isEmpty()) {
            if (!v.is<JsonObject>() || !v.as<JsonObject>()[seg].is<JsonVariant>()) {
                return JsonVariant();
            }
            v = v[seg];
        }
        if (index >= 0) {
            if (!v.is<JsonArray>() || index >= static_cast<int>(v.size())) {
                return JsonVariant();
            }
            v = v[index];
        }
        start = end + 1;
    }
    return v;
}

void saveDoc(JsonDocument& doc) {
    String field;
    String error;
    const int code = updateConfig(doc.as<JsonVariantConst>(), field, error);
    if (code > 0) {
        Serial.printf_P(PSTR("Error: %s%s%s\n"), field.c_str(), field.isEmpty() ? "" : ": ", error.c_str());
        return;
    }
    Serial.println(code < 0 ? F("Saved, restarting for the hardware change ...") : F("Saved."));
}

void cmdStatus() {
    const uint32_t now = millis();
    Serial.printf_P(PSTR("Firmware   %s, uptime %lus, reset \"%s\" (BOOT reason %u)\n"), FIRMWARE_VERSION,
                    now / 1000, ESP.getResetReason().c_str(), bootReasonCode());
    Serial.printf_P(PSTR("Heap       %u free, largest block %u, fragmentation %u%%\n"), ESP.getFreeHeap(),
                    ESP.getMaxFreeBlockSize(), ESP.getHeapFragmentation());
    Serial.printf_P(PSTR("Device     %s (id %s), flash %u KB, sketch %u KB (+%u KB free)\n"), config.wifi.hostname,
                    deviceId(), ESP.getFlashChipRealSize() / 1024, ESP.getSketchSize() / 1024,
                    ESP.getFreeSketchSpace() / 1024);
    Serial.printf_P(PSTR("Relays     %u x %s%s\n"), relayCount(), relayDriverName(config.relay.driver),
                    config.relay.driver == RelayDriver::Gpio ? (config.relay.activeLow ? ", active low" : ", active high")
                                                             : "");
    for (uint8_t i = 0; i < relayCount(); ++i) {
        const relaycore::RelayLogic& r = relayLogic(i);
        Serial.printf_P(PSTR("  %u %-12s %s by %s %lus ago, off in %lus, %lu switches, on %lus total\n"), i + 1,
                        config.relay.channels[i].name, r.on() ? "ON " : "OFF", relaycore::sourceName(r.lastSource()),
                        (now - r.lastChangeMs()) / 1000, (r.offInMs(now) + 999) / 1000, r.switches(),
                        r.onSeconds(now));
    }
    Serial.printf_P(PSTR("WiFi       %s, SSID \"%s\", IP %s, RSSI %d\n"), net::wifiStateName(), config.wifi.ssid,
                    WiFi.localIP().toString().c_str(), WiFi.RSSI());
    if (net::wifiSetupApActive()) {
        Serial.printf_P(PSTR("Setup AP   \"%s\" / %s, IP 192.168.4.1, %d client(s)\n"), setupApSsid(),
                        kSetupApPassword, WiFi.softAPgetStationNum());
    }
    Serial.printf_P(PSTR("MQTT       %s (%s:%u, base %s)\n"), config.mqtt.enabled ? net::mqttStateName() : "disabled",
                    config.mqtt.host, config.mqtt.port, config.mqtt.baseTopic);
    const net::PnmtStats& p = net::pnmtStats();
    Serial.printf_P(PSTR("PNMT       %s, server %s, sent %u, answered %u, timeouts %u, rejected %u, fcnt %u\n"),
                    net::pnmtStateName(), p.serverIp.c_str(), p.sent, p.answered, p.timeouts, p.rejected, p.fcnt);
    Serial.printf_P(PSTR("Heartbeat  %s\n"), heartbeatStateName());
    Serial.printf_P(PSTR("LED        %s\n"), hw::ledStateName());
}

void cmdScan() {
    Serial.println(F("Scanning ..."));
    const int n = WiFi.scanNetworks();
    for (int i = 0; i < n; ++i) {
        Serial.printf_P(PSTR("%4d dBm  ch %2d  %s  %s\n"), WiFi.RSSI(i), WiFi.channel(i),
                        WiFi.encryptionType(i) == ENC_TYPE_NONE ? "open  " : "secure", WiFi.SSID(i).c_str());
    }
    WiFi.scanDelete();
}

void cmdWifi(String rest) {
    if (rest.isEmpty()) {
        Serial.println(F("Usage: wifi scan | wifi <ssid> [password]   (use \"quotes\" for SSIDs with spaces)"));
        return;
    }
    if (rest == "scan") {
        cmdScan();
        return;
    }
    String ssid;
    if (rest.startsWith("\"")) {
        const int q = rest.indexOf('"', 1);
        if (q < 0) {
            Serial.println(F("Error: missing closing quote"));
            return;
        }
        ssid = rest.substring(1, q);
        rest = rest.substring(q + 1);
        rest.trim();
    } else {
        ssid = nextWord(rest);
    }
    JsonDocument doc;
    doc["wifi"]["ssid"] = ssid;
    doc["wifi"]["password"] = rest;
    saveDoc(doc);
}

void cmdGet(const String& path) {
    JsonDocument doc;
    configToJson(config, doc, true);
    JsonVariant v = resolve(doc.as<JsonVariant>(), path);
    if (v.isNull()) {
        Serial.println(F("Error: unknown key"));
        return;
    }
    serializeJsonPretty(v, Serial);
    Serial.println();
}

void cmdSet(String rest) {
    const String path = nextWord(rest);
    if (path.isEmpty()) {
        Serial.println(F("Usage: set <key> <value>   e.g. set mqtt.host 192.168.1.10, set pnmt.events true"));
        return;
    }
    JsonDocument doc;
    configToJson(config, doc, true);  // masked secrets keep the stored values
    JsonVariant v = resolve(doc.as<JsonVariant>(), path);
    if (v.isNull()) {
        Serial.println(F("Error: unknown key (see \"get\")"));
        return;
    }
    // true/false, a plain number, "quoted string", {object} or [array] are JSON; anything else is text.
    const char* q = rest.c_str() + (rest.startsWith("-") ? 1 : 0);
    bool number = *q != '\0';
    for (; *q; ++q) {
        number = number && isdigit(static_cast<unsigned char>(*q));
    }
    const bool json = number || rest == "true" || rest == "false" || rest.startsWith("\"") ||
                      rest.startsWith("{") || rest.startsWith("[");
    JsonDocument value;
    if (json && deserializeJson(value, rest) == DeserializationError::Ok) {
        v.set(value.as<JsonVariantConst>());
    } else if (json && !number) {
        Serial.println(F("Error: invalid JSON value"));
        return;
    } else {
        v.set(rest);
    }
    saveDoc(doc);
}

void cmdConfig(String rest) {
    const String sub = nextWord(rest);
    if (sub == "export") {
        JsonDocument doc;
        configToJson(config, doc, false);  // serial only: secrets in clear text
        serializeJson(doc, Serial);
        Serial.println();
    } else if (sub == "import") {
        JsonDocument doc;
        const DeserializationError err = deserializeJson(doc, rest);
        if (err) {
            Serial.printf_P(PSTR("Error: invalid JSON: %s\n"), err.c_str());
            return;
        }
        saveDoc(doc);
    } else {
        Serial.println(F("Usage: config export | config import <json on one line>"));
    }
}

void cmdPnmt(const String& sub) {
    if (sub == "heartbeat") {
        net::pnmtSendNow();
        Serial.println(F("Heartbeat queued."));
    } else if (sub == "reset-counter") {
        net::pnmtResetCounter();
        Serial.println(F("Frame counter reset to 1."));
    } else if (sub == "events") {
        const auto evs = net::pnmtPendingEvents();
        if (evs.empty()) {
            Serial.println(F("No pending events."));
        }
        for (const auto& e : evs) {
            Serial.printf_P(PSTR("#%u ch %u code %u %s, attempts %u, next %lds: %s\n"), e.ticket, e.channel, e.code,
                            net::pnmtEventStateName(e.state), e.attempts, static_cast<long>(e.nextRetryIn),
                            e.message.c_str());
        }
    } else {
        Serial.println(F("Usage: pnmt heartbeat | reset-counter | events"));
    }
}

void printResult(const CommandResult& r) {
    Serial.printf_P(PSTR("[%u] %s\n"), r.status, r.result.c_str());
    if (r.restart) {
        scheduleRestart(500, RestartReason::Command);
    }
}

void cmdHelp() {
    Serial.println(F(
        "Commands:\n"
        "  version                     firmware version\n"
        "  status                      device, relay, WiFi, MQTT, PNMT\n"
        "  relay [n] on|off|toggle     switch relay n (default 1)\n"
        "  pulse [n] [seconds]         relay n on, then off after N s (default: its pulseSeconds)\n"
        "  wifi scan                   list networks\n"
        "  wifi <ssid> [password]      set WiFi and connect (\"quotes\" for spaces)\n"
        "  get [key]                   show config, e.g. get mqtt, get relay.channels[0]\n"
        "  set <key> <value>           change config, e.g. set mqtt.enabled true\n"
        "  config export|import <json> whole config as one JSON line\n"
        "  pnmt heartbeat|reset-counter|events\n"
        "  cmd <path> [arg]            run a PNMT/MQTT command, e.g. cmd get/info\n"
        "  identify | setup-ap | reboot | factory-reset yes"));
}

void execute(String text) {
    text.trim();
    if (text.isEmpty()) {
        return;
    }
    String rest = text;
    const String cmd = nextWord(rest);
    if (cmd == "help" || cmd == "?") {
        cmdHelp();
    } else if (cmd == "version") {
        Serial.printf_P(PSTR("%s v%s (built %s %s)\n"), FIRMWARE_NAME, FIRMWARE_VERSION, __DATE__, __TIME__);
    } else if (cmd == "status") {
        cmdStatus();
    } else if (cmd == "relay" || cmd == "pulse") {
        // relay [n] on|off|toggle, pulse [n] [seconds]: a leading number is the relay when another word follows
        String path = "cmd/" + cmd;
        String r2 = rest;
        const String first = nextWord(r2);
        if (cmd == "relay" ? !r2.isEmpty() : (!r2.isEmpty() && first.length() == 1)) {
            path += "/" + first;
            rest = r2;
        }
        printResult(runCommand(path, rest, relaycore::Source::Cli));
    } else if (cmd == "wifi") {
        cmdWifi(rest);
    } else if (cmd == "get") {
        cmdGet(rest);
    } else if (cmd == "set") {
        cmdSet(rest);
    } else if (cmd == "config") {
        cmdConfig(rest);
    } else if (cmd == "pnmt") {
        cmdPnmt(rest);
    } else if (cmd == "cmd") {
        const String path = nextWord(rest);
        printResult(runCommand(path, rest, relaycore::Source::Cli));
    } else if (cmd == "identify") {
        hw::ledIdentify(10000);
        Serial.println(F("LED blinking for 10 s."));
    } else if (cmd == "setup-ap") {
        net::wifiOpenSetupAp(300);
        Serial.printf_P(PSTR("Setup AP \"%s\" / %s open for 5 min.\n"), setupApSsid(), kSetupApPassword);
    } else if (cmd == "reboot") {
        Serial.println(F("Rebooting ..."));
        scheduleRestart(200, RestartReason::Command);
    } else if (cmd == "factory-reset") {
        if (rest != "yes") {
            Serial.println(F("Type \"factory-reset yes\" to erase the configuration."));
            return;
        }
        configFactoryReset();
        Serial.println(F("Configuration erased, rebooting ..."));
        scheduleRestart(200, RestartReason::Command);
    } else {
        Serial.printf_P(PSTR("Unknown command \"%s\", type \"help\".\n"), cmd.c_str());
    }
}

}  // namespace

void cliBegin() {
    active = serialUse() == SerialUse::Full;
    if (active) {
        Serial.println(F("Serial CLI ready, type \"help\"."));
        prompt();
    }
}

void cliLoop() {
    if (!active) {
        return;
    }
    while (Serial.available()) {
        const char c = static_cast<char>(Serial.read());
        if (c == '\r' || c == '\n') {
            if (c == '\n' && lastWasCr) {
                lastWasCr = false;
                continue;
            }
            lastWasCr = c == '\r';
            Serial.println();
            execute(line);
            line = "";
            prompt();
        } else if (c == '\b' || c == 0x7F) {
            lastWasCr = false;
            if (!line.isEmpty()) {
                line.remove(line.length() - 1);
                Serial.print(F("\b \b"));
            }
        } else if (c >= 0x20 && line.length() < kMaxLine) {
            lastWasCr = false;
            line += c;
            Serial.print(c);  // echo
        }
    }
}

}  // namespace app

#else

namespace app {

void cliBegin() {}
void cliLoop() {}

}  // namespace app

#endif
