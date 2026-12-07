#include "app.h"

#include <ESP8266WiFi.h>
#ifndef RELAY_NO_MDNS
#include <ESP8266mDNS.h>
#endif
#include <user_interface.h>

#include <memory>

#include "button.h"
#include "cli.h"
#include "commands.h"
#include "health.h"
#include "hw/led.h"
#include "log.h"
#include "net/mqtt_service.h"
#include "net/pnmt_client.h"
#include "net/web_portal.h"
#include "net/wifi_manager.h"
#include "relay.h"
#include "reporter.h"
#include "rtc_state.h"
#include "version.h"

namespace app {

namespace {

constexpr uint32_t kTelemetryIntervalMs = 60000;
constexpr uint32_t kRestartMagic = 0x52535400;  // "RST" + reason in the low byte
constexpr const char* kBootCountPath = "/boot.cnt";
constexpr uint8_t kPowerCyclesForAp = 4;
constexpr uint32_t kPowerCycleWindowMs = 10000;
constexpr uint32_t kSetupApSeconds = 300;

uint8_t bootReason = 0;
bool cold = true;
SerialUse serial = SerialUse::Full;
uint32_t restartAtMs = 0;
RestartReason restartReason = RestartReason::Software;
uint32_t lastTelemetryMs = 0;
uint32_t seenConnections = 0;
bool mdnsStarted = false;
bool bootCountPending = false;
int discoveryStep = -1;  // -1 = nothing to publish

uint8_t computeBootReason(uint32_t rst) {
    const uint32_t marker = rtcTakeRestartMarker();
    switch (rst) {
        case REASON_DEFAULT_RST: return 1;
        case REASON_WDT_RST:
        case REASON_SOFT_WDT_RST: return 2;
        case REASON_EXCEPTION_RST: return 128;
        case REASON_SOFT_RESTART:
            if ((marker & 0xFFFFFF00u) == kRestartMagic) {
                return static_cast<uint8_t>(marker & 0xFF);
            }
            return 4;
        default: return 0;
    }
}

SerialUse decideSerial() {
    if (config.relay.driver == RelayDriver::LcTech || (config.led.enabled && config.led.pin == 1)) {
        return SerialUse::Off;
    }
    if (config.button.enabled && config.button.pin == 3) {
        return SerialUse::TxOnly;
    }
    return SerialUse::Full;
}

void beginSerial() {
    serial = decideSerial();
    switch (serial) {
        case SerialUse::Full: Serial.begin(115200); break;
        case SerialUse::TxOnly: Serial.begin(115200, SERIAL_8N1, SERIAL_TX_ONLY); break;
        default: break;  // the LC-Tech driver opens the UART at 9600 itself
    }
    serialLog = serial != SerialUse::Off;
}

// Power cycled kPowerCyclesForAp times, each within 10 s of boot -> setup AP.
bool checkPowerCycles() {
    if (!cold) {
        return false;
    }
    uint32_t count = 0;
    stateRead(kBootCountPath, count);
    bool trigger = false;
    const uint8_t next = relaycore::powerCycleStep(static_cast<uint8_t>(min<uint32_t>(count, 250)),
                                                   kPowerCyclesForAp, trigger);
    stateWrite(kBootCountPath, next);
    bootCountPending = next != 0;
    return trigger;
}

hw::LedSettings ledSettings() {
    hw::LedSettings s;
    s.enabled = config.led.enabled;
    s.pin = config.led.pin;
    s.activeLow = config.led.activeLow;
    s.mirrorRelay = config.led.mode == LedMode::Relay;
    return s;
}

bool mqttOn() {
    return config.mqtt.enabled && config.mqtt.host[0];
}

void configureMqtt() {
    net::MqttSettings s;
    if (mqttOn()) {
        s.host = config.mqtt.host;
        s.port = config.mqtt.port;
        s.user = config.mqtt.user;
        s.password = config.mqtt.password;
        s.clientId = config.wifi.hostname;
        s.baseTopic = config.mqtt.baseTopic;
    }
    net::mqttConfigure(s);
}

void publishTelemetry() {
    JsonDocument doc;
    doc["rssi"] = WiFi.RSSI();
    doc["ip"] = WiFi.localIP().toString();
    doc["uptime"] = millis() / 1000;
    doc["heap"] = ESP.getFreeHeap();
    doc["pnmt"] = net::pnmtStateName();
    JsonArray relays = doc["relays"].to<JsonArray>();
    for (uint8_t i = 0; i < relayCount(); ++i) {
        relays.add(relayIsOn(i) ? "on" : "off");
    }
    String out;
    serializeJson(doc, out);
    net::mqttPublish(String(config.mqtt.baseTopic) + "/telemetry", out, true);
}

// ---- Home Assistant discovery: one message per loop pass, to keep the heap peak low ----

void addDevice(JsonDocument& doc) {
    JsonObject dev = doc["device"].to<JsonObject>();
    dev["identifiers"].to<JsonArray>().add(String("esp01relay_") + deviceId());
    dev["name"] = config.wifi.hostname;
    dev["manufacturer"] = "uisa.ch";
    dev["model"] = FIRMWARE_NAME;
    dev["sw_version"] = FIRMWARE_VERSION;
    dev["configuration_url"] = "http://" + WiFi.localIP().toString() + "/";
}

void publishEntity(const char* component, const char* key, JsonDocument& doc) {
    const String uid = String("esp01relay_") + deviceId();
    doc["unique_id"] = uid + "_" + key;
    doc["object_id"] = String(config.wifi.hostname) + "_" + key;
    doc["availability_topic"] = String(config.mqtt.baseTopic) + "/status";
    addDevice(doc);
    String payload;
    serializeJson(doc, payload);
    net::mqttPublish(String(config.mqtt.discoveryPrefix) + "/" + component + "/" + uid + "/" + key + "/config",
                     payload, true);
}

void removeEntity(const char* component, const String& key) {
    const String uid = String("esp01relay_") + deviceId();
    net::mqttPublish(String(config.mqtt.discoveryPrefix) + "/" + component + "/" + uid + "/" + key + "/config", "",
                     true);
}

// Steps: 0-3 switch per relay slot, 4-7 pulse button per relay slot (unused slots are removed), then device
// entities. Returns false when all entities are published.
bool publishDiscoveryStep(int step) {
    const String base = config.mqtt.baseTopic;
    JsonDocument d;
    if (step < 2 * kMaxRelays) {
        const uint8_t ch = step % kMaxRelays;
        const bool pulse = step >= kMaxRelays;
        const String n = String(ch + 1);
        const String key = (pulse ? "pulse_" : "relay_") + n;
        if (ch >= relayCount()) {
            removeEntity(pulse ? "button" : "switch", key);
            return true;
        }
        const String topic = base + "/relay/" + n + "/";
        if (pulse) {
            d["name"] = String("Pulse ") + config.relay.channels[ch].name;
            d["command_topic"] = topic + "pulse";
            d["payload_press"] = "";
            publishEntity("button", key.c_str(), d);
            return true;
        }
        d["name"] = config.relay.channels[ch].name;
        d["command_topic"] = topic + "set";
        if (config.mqtt.publishState) {
            d["state_topic"] = topic + "state";
        } else {
            d["optimistic"] = true;
        }
        d["payload_on"] = "ON";
        d["payload_off"] = "OFF";
        publishEntity("switch", key.c_str(), d);
        return true;
    }
    switch (step - 2 * kMaxRelays) {
        case 0:
            d["name"] = "Reboot";
            d["command_topic"] = base + "/cmd/reboot";
            d["payload_press"] = "1";
            d["device_class"] = "restart";
            d["entity_category"] = "config";
            publishEntity("button", "reboot", d);
            return true;
        case 1:
            d["name"] = "Identify";
            d["command_topic"] = base + "/cmd/identify";
            d["payload_press"] = "10";
            d["device_class"] = "identify";
            d["entity_category"] = "config";
            publishEntity("button", "identify", d);
            return true;
        case 2:
            d["name"] = "WiFi signal";
            d["state_topic"] = base + "/telemetry";
            d["value_template"] = "{{ value_json.rssi }}";
            d["unit_of_measurement"] = "dBm";
            d["device_class"] = "signal_strength";
            d["state_class"] = "measurement";
            d["entity_category"] = "diagnostic";
            publishEntity("sensor", "rssi", d);
            return true;
        case 3:
            d["name"] = "Uptime";
            d["state_topic"] = base + "/telemetry";
            d["value_template"] = "{{ value_json.uptime }}";
            d["unit_of_measurement"] = "s";
            d["device_class"] = "duration";
            d["entity_category"] = "diagnostic";
            publishEntity("sensor", "uptime", d);
            return true;
        case 4:
            d["name"] = "PNMT";
            d["state_topic"] = base + "/telemetry";
            d["value_template"] = "{{ value_json.pnmt }}";
            d["entity_category"] = "diagnostic";
            publishEntity("sensor", "pnmt", d);
            return true;
        default:
            return false;
    }
}

void publishResult(const String& path, const CommandResult& r) {
    JsonDocument doc;
    doc["cmd"] = path;
    doc["status"] = r.status;
    doc["result"] = r.result;
    String out;
    serializeJson(doc, out);
    net::mqttPublish(String(config.mqtt.baseTopic) + "/result", out, false);
}

void processMqtt() {
    const String base = config.mqtt.baseTopic;
    const String cmdPrefix = base + "/cmd/";
    net::MqttMessage msg;
    for (int i = 0; i < 4 && net::mqttPoll(msg); ++i) {
        String path;
        const String relayPrefix = base + "/relay/";
        if (msg.topic.startsWith(relayPrefix)) {
            // <base>/relay/<n>/set -> cmd/relay/<n>, <base>/relay/<n>/pulse -> cmd/pulse/<n>
            const String rest = msg.topic.substring(relayPrefix.length());
            const int slash = rest.indexOf('/');
            const String leaf = slash < 0 ? String() : rest.substring(slash + 1);
            if (leaf != "set" && leaf != "pulse") {
                continue;
            }
            path = (leaf == "set" ? "cmd/relay/" : "cmd/pulse/") + rest.substring(0, slash);
        } else if (msg.topic.startsWith(cmdPrefix)) {
            // <base>/cmd/relay -> cmd/relay, <base>/cmd/get/state -> get/state, <base>/cmd/ping -> ping
            const String rest = msg.topic.substring(cmdPrefix.length());
            path = (rest.startsWith("get/") || rest == "ping") ? rest : "cmd/" + rest;
        } else {
            continue;
        }
        const CommandResult r = runCommand(path, msg.payload, relaycore::Source::Mqtt);
        if (r.status != 0) {
            LOGF("[mqtt] %s rejected: %s", path.c_str(), r.result.c_str());
        }
        if (msg.topic.startsWith(cmdPrefix)) {
            publishResult(path, r);
        }
        if (r.restart) {
            scheduleRestart(500, RestartReason::Command);
        }
    }
    const uint32_t connections = net::mqttConnectionCount();
    if (connections != seenConnections && net::mqttConnected()) {
        seenConnections = connections;
        reportMqttState();
        publishTelemetry();
        lastTelemetryMs = millis();
        discoveryStep = config.mqtt.discovery ? 0 : -1;
        return;
    }
    if (!net::mqttConnected()) {
        return;
    }
    if (discoveryStep >= 0 && !publishDiscoveryStep(discoveryStep++)) {
        discoveryStep = -1;
    }
    if (millis() - lastTelemetryMs > kTelemetryIntervalMs) {
        lastTelemetryMs = millis();
        publishTelemetry();
    }
}

void maintainMdns() {
#ifndef RELAY_NO_MDNS
    if (!mdnsStarted && net::wifiState() == net::WifiState::Connected) {
        mdnsStarted = MDNS.begin(config.wifi.hostname);
        if (mdnsStarted) {
            MDNS.addService("http", "tcp", 80);
        }
    }
    if (mdnsStarted) {
        MDNS.update();
    }
#endif
}

void applyConfig(const Config& previous) {
    if (strcmp(previous.wifi.ssid, config.wifi.ssid) != 0 ||
        strcmp(previous.wifi.password, config.wifi.password) != 0 ||
        strcmp(previous.wifi.hostname, config.wifi.hostname) != 0) {
#ifndef RELAY_NO_MDNS
        if (mdnsStarted) {
            MDNS.end();
            mdnsStarted = false;
        }
#endif
        net::wifiBegin();
    }
    configureMqtt();
    net::pnmtConfigure();
    relayConfigure();
    hw::ledSetMirror(config.led.mode == LedMode::Relay);
    if (net::mqttConnected()) {
        discoveryStep = config.mqtt.discovery ? 0 : -1;
    }
}

}  // namespace

uint8_t bootReasonCode() {
    return bootReason;
}

bool coldBoot() {
    return cold;
}

SerialUse serialUse() {
    return serial;
}

void setup() {
    const uint32_t rst = ESP.getResetInfoPtr()->reason;
    cold = rst == REASON_DEFAULT_RST || rst == REASON_EXT_SYS_RST;
    rtcBegin(cold);
    relayEarlyBegin();  // software restart: relay back to its state before anything else
    bootReason = computeBootReason(rst);

    configBegin();
    beginSerial();
    LOGF("\n=====================================");
    LOGF(FIRMWARE_NAME " v" FIRMWARE_VERSION " (%s)", deviceId());
    LOGF("Reset: %s, BOOT reason %u", ESP.getResetReason().c_str(), bootReason);
    LOGF("=====================================");

    const bool openAp = checkPowerCycles();
    hw::ledBegin(ledSettings());
    hw::ledSetSystem(hw::LedSystem::Booting);
    relayBegin();

    net::wifiBegin();
    if (openAp) {
        LOGF("[boot] %u quick power cycles: opening the setup AP", kPowerCyclesForAp);
        net::wifiOpenSetupAp(kSetupApSeconds);
    }
    net::mqttBegin();
    configureMqtt();
    net::webBegin();
    net::pnmtBegin();
    buttonBegin();
    healthBegin();
    LOGF("[boot] ready, heap %u (largest block %u)", ESP.getFreeHeap(), ESP.getMaxFreeBlockSize());
    cliBegin();
}

void loop() {
    net::wifiLoop();
    net::webLoop();
    maintainMdns();
    net::mqttLoop();
    processMqtt();
    net::pnmtLoop();
    relayLoop();
    buttonLoop();
    healthLoop();
    hw::ledLoop();
    cliLoop();
    if (bootCountPending && millis() > kPowerCycleWindowMs) {
        bootCountPending = false;
        stateWrite(kBootCountPath, 0);
    }
    if (restartAtMs && static_cast<int32_t>(millis() - restartAtMs) >= 0) {
        restartNow(restartReason);
    }
    delay(1);
}

int updateConfig(JsonVariantConst doc, String& field, String& error) {
    if (!configValidate(doc, field, error)) {
        return 400;
    }
    std::unique_ptr<Config> previous(new Config(config));
    configFromJson(doc, config);
    if (!configSave()) {
        config = *previous;
        field = "";
        error = F("saving failed");
        return 500;
    }
    if (hardwareChanged(*previous, config)) {
        // Pins, driver and serial use are set up at boot only.
        LOGF("[config] hardware settings changed, restarting");
        relayPrepareRestart(config);
        scheduleRestart(1000, RestartReason::Software);
        return -1;
    }
    applyConfig(*previous);
    return 0;
}

void scheduleRestart(uint32_t delayMs, RestartReason reason) {
    restartReason = reason;
    restartAtMs = millis() + delayMs;
    if (restartAtMs == 0) {
        restartAtMs = 1;
    }
}

void restartNow(RestartReason reason) {
    rtcSetRestartMarker(kRestartMagic | static_cast<uint8_t>(reason));
    LOGF("[app] restart (reason %u)", static_cast<uint8_t>(reason));
    delay(50);
    ESP.restart();
}

}  // namespace app
