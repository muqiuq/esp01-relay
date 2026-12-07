#include "config.h"

#include <ESP8266WiFi.h>
#include <LittleFS.h>
#include <pnmt.h>

#include <memory>

#include "log.h"

namespace app {

Config config;

namespace {

constexpr const char* kPath = "/config.json";
constexpr const char* kBackupPath = "/config.bak.json";
constexpr const char* kTmpPath = "/config.tmp.json";

const char* const kDrivers[] = {"gpio", "lctech"};
const char* const kPowerOn[] = {"off", "on", "last"};
const char* const kFailsafe[] = {"none", "off", "on"};
const char* const kButtonActions[] = {"toggle", "pulse", "none"};
const char* const kLedModes[] = {"relay", "off"};

template <size_t N>
void copyStr(char (&dst)[N], const char* s) {
    const size_t len = relaycore::utf8Cut(s, strlen(s), N - 1);
    memcpy(dst, s, len);
    dst[len] = '\0';
}

template <size_t N>
void readStr(JsonVariantConst v, char (&dst)[N]) {
    if (v.is<const char*>()) {
        copyStr(dst, v.as<const char*>());
    }
}

template <size_t N>
void readSecret(JsonVariantConst v, char (&dst)[N]) {
    if (v.is<const char*>() && strcmp(v.as<const char*>(), kSecretMask) != 0) {
        copyStr(dst, v.as<const char*>());
    }
}

// Integers only (the UI sends whole numbers); clamped to [lo, hi].
template <typename T>
void readNum(JsonVariantConst v, T& target, T lo, T hi) {
    int64_t x;
    if (v.is<unsigned long>()) {
        x = v.as<unsigned long>();
    } else if (v.is<long>()) {
        x = v.as<long>();
    } else {
        return;
    }
    target = static_cast<T>(x < static_cast<int64_t>(lo) ? lo : x > static_cast<int64_t>(hi) ? hi : x);
}

void readBool(JsonVariantConst v, bool& target) {
    if (v.is<bool>()) {
        target = v.as<bool>();
    }
}

int enumIndex(const char* name, const char* const* names, size_t count) {
    for (size_t i = 0; name && i < count; ++i) {
        if (strcmp(name, names[i]) == 0) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

template <typename T, size_t N>
void readEnum(JsonVariantConst v, const char* const (&names)[N], T& target) {
    if (v.is<const char*>()) {
        const int i = enumIndex(v.as<const char*>(), names, N);
        if (i >= 0) {
            target = static_cast<T>(i);
        }
    }
}

void readSources(JsonVariantConst v, uint16_t& mask) {
    if (!v.is<JsonArrayConst>()) {
        return;
    }
    uint16_t m = 0;
    for (JsonVariantConst s : v.as<JsonArrayConst>()) {
        relaycore::Source src;
        if (relaycore::sourceFromName(s.as<const char*>(), src)) {
            m |= relaycore::sourceBit(src);
        }
    }
    mask = m;
}

void putSources(JsonObject o, const char* key, uint16_t mask) {
    JsonArray a = o[key].to<JsonArray>();
    for (size_t i = 0; i < relaycore::kSourceCount; ++i) {
        const auto s = static_cast<relaycore::Source>(i);
        if (mask & relaycore::sourceBit(s)) {
            a.add(relaycore::sourceName(s));
        }
    }
}

void putSecret(JsonObject o, const char* key, const char* value, bool mask) {
    o[key] = (mask && *value) ? kSecretMask : value;
}

void trimSlashes(char* s) {
    size_t n = strlen(s);
    while (n > 0 && s[n - 1] == '/') {
        s[--n] = '\0';
    }
}

bool fail(String& field, String& error, const String& f, const String& e) {
    field = f;
    error = e;
    return false;
}

struct StrField {
    const char* section;
    const char* key;
    uint8_t max;
};

const StrField kStrFields[] = {
    {"wifi", "ssid", 32},          {"wifi", "password", 64},        {"wifi", "hostname", 32},
    {"web", "password", 64},       {"mqtt", "host", 64},
    {"mqtt", "user", 64},          {"mqtt", "password", 64},        {"mqtt", "baseTopic", 64},
    {"mqtt", "discoveryPrefix", 32}, {"pnmt", "host", 64},          {"pnmt", "key", 32},
    {"pnmt", "eventMessage", 64},  {"health", "httpHeartbeatUrl", 128},
};

struct EnumField {
    const char* section;
    const char* key;
    const char* const* names;
    uint8_t count;
};

const EnumField kEnumFields[] = {
    {"relay", "driver", kDrivers, 2},  {"relay", "failsafe", kFailsafe, 3},
    {"button", "action", kButtonActions, 3}, {"led", "mode", kLedModes, 2},
};

bool validHostname(const char* h) {
    if (!*h) {
        return false;
    }
    for (const char* p = h; *p; ++p) {
        if (!isalnum(static_cast<unsigned char>(*p)) && *p != '-') {
            return false;
        }
    }
    return h[0] != '-';
}

bool loadFile(const char* path, Config& c) {
    File f = LittleFS.open(path, "r");
    if (!f) {
        return false;
    }
    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) {
        LOGF("[config] %s invalid: %s", path, err.c_str());
        return false;
    }
    configFromJson(doc.as<JsonVariantConst>(), c);
    return true;
}

}  // namespace

const char* relayDriverName(RelayDriver d) {
    return kDrivers[static_cast<size_t>(d) % 2];
}

const char* powerOnName(PowerOn p) {
    return kPowerOn[static_cast<size_t>(p) % 3];
}

const char* failsafeName(relaycore::Failsafe f) {
    return kFailsafe[static_cast<size_t>(f) % 3];
}

const char* deviceId() {
    static char id[7] = "";
    if (!id[0]) {
        uint8_t mac[6];
        WiFi.macAddress(mac);
        snprintf(id, sizeof(id), "%02x%02x%02x", mac[3], mac[4], mac[5]);
    }
    return id;
}

const char* setupApSsid() {
    static char ssid[24] = "";
    if (!ssid[0]) {
        snprintf(ssid, sizeof(ssid), "ESP01-Relay-%s", deviceId());
    }
    return ssid;
}

Config defaultConfig() {
    Config c;
    snprintf(c.wifi.hostname, sizeof(c.wifi.hostname), "relay-%s", deviceId());
    snprintf(c.mqtt.baseTopic, sizeof(c.mqtt.baseTopic), "relay/%s", deviceId());
    for (uint8_t i = 0; i < kMaxRelays; ++i) {
        snprintf(c.relay.channels[i].name, sizeof(c.relay.channels[i].name), "Relay %u", i + 1);
    }
    c.relay.channels[1].pin = 2;  // second GPIO relay (DIY boards); the LED must move or be disabled
    return c;
}

bool configValidate(JsonVariantConst j, String& field, String& error) {
    if (!j.is<JsonObjectConst>()) {
        return fail(field, error, "", "config must be a JSON object");
    }
    for (const StrField& f : kStrFields) {
        JsonVariantConst v = j[f.section][f.key];
        const String path = String(f.section) + "." + f.key;
        if (v.isNull()) {
            continue;
        }
        if (!v.is<const char*>()) {
            return fail(field, error, path, "must be text");
        }
        if (strlen(v.as<const char*>()) > f.max) {
            return fail(field, error, path, "at most " + String(f.max) + " bytes");
        }
    }
    for (const EnumField& f : kEnumFields) {
        JsonVariantConst v = j[f.section][f.key];
        if (!v.isNull() && enumIndex(v.as<const char*>(), f.names, f.count) < 0) {
            String allowed;
            for (size_t i = 0; i < f.count; ++i) {
                allowed += (i ? ", " : "") + String(f.names[i]);
            }
            return fail(field, error, String(f.section) + "." + f.key, "must be one of " + allowed);
        }
    }
    JsonVariantConst suite = j["pnmt"]["suite"];
    if (!suite.isNull() && strcmp(suite | "", "none") != 0 && strcmp(suite | "", "hmac-sha1-64") != 0) {
        return fail(field, error, "pnmt.suite", "must be none or hmac-sha1-64");
    }
    for (const char* section : {"mqtt", "pnmt"}) {
        JsonVariantConst s = j[section]["eventSources"];
        if (s.isNull()) {
            continue;
        }
        if (!s.is<JsonArrayConst>()) {
            return fail(field, error, String(section) + ".eventSources", "must be a list of sources");
        }
        for (JsonVariantConst v : s.as<JsonArrayConst>()) {
            relaycore::Source src;
            if (!relaycore::sourceFromName(v.as<const char*>(), src)) {
                return fail(field, error, String(section) + ".eventSources",
                            "unknown source (web, api, mqtt, pnmt, button, cli, boot, timer, failsafe)");
            }
        }
    }

    JsonVariantConst chans = j["relay"]["channels"];
    if (!chans.isNull()) {
        if (!chans.is<JsonArrayConst>() || chans.size() > kMaxRelays) {
            return fail(field, error, "relay.channels", "list of at most 4 channels");
        }
        size_t i = 0;
        for (JsonVariantConst ch : chans.as<JsonArrayConst>()) {
            const String base = "relay.channels." + String(i++);
            JsonVariantConst name = ch["name"];
            if (!name.isNull() && (!name.is<const char*>() || strlen(name.as<const char*>()) > 24)) {
                return fail(field, error, base + ".name", "text, at most 24 bytes");
            }
            JsonVariantConst po = ch["powerOn"];
            if (!po.isNull() && enumIndex(po.as<const char*>(), kPowerOn, 3) < 0) {
                return fail(field, error, base + ".powerOn", "must be one of off, on, last");
            }
        }
    }

    // Checks on the result: the document applied on top of the current config.
    std::unique_ptr<Config> c(new Config(config));
    configFromJson(j, *c);
    if (!validHostname(c->wifi.hostname)) {
        return fail(field, error, "wifi.hostname", "letters, digits and '-' only");
    }
    const bool lctech = c->relay.driver == RelayDriver::LcTech;
    if (!lctech && c->relay.count > kMaxGpioRelays) {
        return fail(field, error, "relay.count", "the GPIO driver supports 1 or 2 relays (GPIO0, GPIO2)");
    }
    if (lctech && c->relay.baud != 9600 && c->relay.baud != 115200) {
        return fail(field, error, "relay.baud", "baud rate must be 9600 or 115200");
    }
    uint8_t usedPins = 0;  // bit mask of relay GPIOs
    for (uint8_t i = 0; !lctech && i < c->relay.count; ++i) {
        const uint8_t pin = c->relay.channels[i].pin;
        const String f = "relay.channels." + String(i) + ".pin";
        if (pin != 0 && pin != 2) {
            return fail(field, error, f, "relay GPIO must be 0 or 2");
        }
        if (usedPins & (1u << pin)) {
            return fail(field, error, f, "each relay needs its own GPIO");
        }
        usedPins |= static_cast<uint8_t>(1u << pin);
    }
    if (c->button.enabled && c->button.relay > c->relay.count) {
        return fail(field, error, "button.relay", "no such relay");
    }
    if (c->button.enabled && c->button.pin != 0 && c->button.pin != 2 && c->button.pin != 3) {
        return fail(field, error, "button.pin", "button GPIO must be 0, 2 or 3");
    }
    if (c->led.enabled && c->led.pin != 1 && c->led.pin != 2) {
        return fail(field, error, "led.pin", "LED GPIO must be 1 (TX) or 2");
    }
    if (c->led.enabled && c->led.pin == 1 && lctech) {
        return fail(field, error, "led.pin", "GPIO 1 (TX) is used by the LC-Tech relay driver");
    }
    if (c->button.enabled && (usedPins & (1u << c->button.pin))) {
        return fail(field, error, "button.pin", "same GPIO as a relay");
    }
    if (c->led.enabled && (usedPins & (1u << c->led.pin))) {
        return fail(field, error, "led.pin", "same GPIO as a relay (disable the LED or use GPIO1)");
    }
    if (c->led.enabled && c->button.enabled && c->led.pin == c->button.pin) {
        return fail(field, error, "led.pin", "same GPIO as the button");
    }
    if (c->mqtt.enabled) {
        if (!c->mqtt.baseTopic[0] || strpbrk(c->mqtt.baseTopic, "#+")) {
            return fail(field, error, "mqtt.baseTopic", "base topic required, no wildcards");
        }
    }
    if (c->pnmt.enabled && c->pnmt.suite == PnmtSuite::HmacSha1_64) {
        uint8_t k[pnmt::kKeyLength];
        if (!pnmt::parseKeyHex(c->pnmt.key, k)) {
            return fail(field, error, "pnmt.key", "key must be 32 hex characters");
        }
    }
    if (c->health.httpHeartbeatUrl[0] && strncmp(c->health.httpHeartbeatUrl, "http://", 7) != 0) {
        return fail(field, error, "health.httpHeartbeatUrl", "URL must start with http:// (HTTPS is not supported)");
    }
    return true;
}

void configFromJson(JsonVariantConst j, Config& c) {
    JsonVariantConst w = j["wifi"];
    readStr(w["ssid"], c.wifi.ssid);
    readSecret(w["password"], c.wifi.password);
    readStr(w["hostname"], c.wifi.hostname);
    readNum<uint16_t>(w["setupApAfterMinutes"], c.wifi.setupApAfterMinutes, 1, 1440);
    readBool(w["rebootOnLoss"], c.wifi.rebootOnLoss);
    readNum<uint16_t>(w["rebootAfterMinutes"], c.wifi.rebootAfterMinutes, 1, 1440);

    readSecret(j["web"]["password"], c.web.password);

    JsonVariantConst r = j["relay"];
    readEnum(r["driver"], kDrivers, c.relay.driver);
    readNum<uint8_t>(r["count"], c.relay.count, 1, kMaxRelays);
    readBool(r["activeLow"], c.relay.activeLow);
    readNum<uint32_t>(r["baud"], c.relay.baud, 1200, 921600);
    readEnum(r["failsafe"], kFailsafe, c.relay.failsafe);
    readNum<uint16_t>(r["failsafeMinutes"], c.relay.failsafeMinutes, 1, 1440);
    JsonArrayConst chans = r["channels"];
    size_t i = 0;
    for (JsonVariantConst cj : chans) {
        if (i >= kMaxRelays) {
            break;
        }
        RelayChannel& ch = c.relay.channels[i++];
        readStr(cj["name"], ch.name);
        readNum<uint8_t>(cj["pin"], ch.pin, 0, 16);
        readEnum(cj["powerOn"], kPowerOn, ch.powerOn);
        readNum<uint32_t>(cj["autoOffSeconds"], ch.autoOffSeconds, 0, 604800);
        readNum<uint16_t>(cj["pulseSeconds"], ch.pulseSeconds, 1, 3600);
        readNum<uint16_t>(cj["maxOnMinutes"], ch.maxOnMinutes, 0, 10080);
    }

    JsonVariantConst b = j["button"];
    readBool(b["enabled"], c.button.enabled);
    readNum<uint8_t>(b["pin"], c.button.pin, 0, 16);
    readNum<uint8_t>(b["relay"], c.button.relay, 1, kMaxRelays);
    readEnum(b["action"], kButtonActions, c.button.action);

    JsonVariantConst l = j["led"];
    readBool(l["enabled"], c.led.enabled);
    readNum<uint8_t>(l["pin"], c.led.pin, 0, 16);
    readBool(l["activeLow"], c.led.activeLow);
    readEnum(l["mode"], kLedModes, c.led.mode);

    JsonVariantConst m = j["mqtt"];
    readBool(m["enabled"], c.mqtt.enabled);
    readStr(m["host"], c.mqtt.host);
    readNum<uint16_t>(m["port"], c.mqtt.port, 1, 65535);
    readStr(m["user"], c.mqtt.user);
    readSecret(m["password"], c.mqtt.password);
    readStr(m["baseTopic"], c.mqtt.baseTopic);
    trimSlashes(c.mqtt.baseTopic);
    readBool(m["discovery"], c.mqtt.discovery);
    readStr(m["discoveryPrefix"], c.mqtt.discoveryPrefix);
    trimSlashes(c.mqtt.discoveryPrefix);
    readBool(m["publishState"], c.mqtt.publishState);
    readBool(m["publishEvents"], c.mqtt.publishEvents);
    readSources(m["eventSources"], c.mqtt.eventSources);

    JsonVariantConst p = j["pnmt"];
    readBool(p["enabled"], c.pnmt.enabled);
    readStr(p["host"], c.pnmt.host);
    readNum<uint16_t>(p["port"], c.pnmt.port, 1, 65535);
    readNum<uint32_t>(p["deviceId"], c.pnmt.deviceId, 0, 0xFFFFFFFFUL);
    if (p["suite"].is<const char*>()) {
        c.pnmt.suite = strcmp(p["suite"].as<const char*>(), "none") == 0 ? PnmtSuite::None : PnmtSuite::HmacSha1_64;
    }
    readSecret(p["key"], c.pnmt.key);
    readNum<uint16_t>(p["heartbeatSeconds"], c.pnmt.heartbeatSeconds, 10, 3600);
    readBool(p["requestAck"], c.pnmt.requestAck);
    readNum<uint16_t>(p["responseTimeoutMs"], c.pnmt.responseTimeoutMs, 200, 10000);
    readBool(p["allowCommands"], c.pnmt.allowCommands);
    readBool(p["events"], c.pnmt.events);
    readNum<uint8_t>(p["eventChannel"], c.pnmt.eventChannel, 0, 252);  // + relay index stays <= 255
    readNum<uint16_t>(p["codeOn"], c.pnmt.codeOn, 0, 65535);
    readNum<uint16_t>(p["codeOff"], c.pnmt.codeOff, 0, 65535);
    readStr(p["eventMessage"], c.pnmt.eventMessage);
    readSources(p["eventSources"], c.pnmt.eventSources);
    readNum<uint16_t>(p["eventRetryBaseSeconds"], c.pnmt.eventRetryBaseSeconds, 1, 3600);
    readNum<uint16_t>(p["eventRetryMaxSeconds"], c.pnmt.eventRetryMaxSeconds, 1, 3600);
    readNum<uint16_t>(p["eventRetryMinutes"], c.pnmt.eventRetryMinutes, 0, 1440);
    if (c.pnmt.eventRetryMaxSeconds < c.pnmt.eventRetryBaseSeconds) {
        c.pnmt.eventRetryMaxSeconds = c.pnmt.eventRetryBaseSeconds;
    }

    JsonVariantConst h = j["health"];
    readStr(h["httpHeartbeatUrl"], c.health.httpHeartbeatUrl);
    readNum<uint16_t>(h["httpHeartbeatSeconds"], c.health.httpHeartbeatSeconds, 10, 3600);
    readNum<uint16_t>(h["rebootAfterMinutes"], c.health.rebootAfterMinutes, 0, 1440);
}

void configToJson(const Config& c, JsonDocument& doc, bool maskSecrets) {
    JsonObject w = doc["wifi"].to<JsonObject>();
    w["ssid"] = c.wifi.ssid;
    putSecret(w, "password", c.wifi.password, maskSecrets);
    w["hostname"] = c.wifi.hostname;
    w["setupApAfterMinutes"] = c.wifi.setupApAfterMinutes;
    w["rebootOnLoss"] = c.wifi.rebootOnLoss;
    w["rebootAfterMinutes"] = c.wifi.rebootAfterMinutes;

    putSecret(doc["web"].to<JsonObject>(), "password", c.web.password, maskSecrets);

    JsonObject r = doc["relay"].to<JsonObject>();
    r["driver"] = relayDriverName(c.relay.driver);
    r["count"] = c.relay.count;
    r["activeLow"] = c.relay.activeLow;
    r["baud"] = c.relay.baud;
    r["failsafe"] = failsafeName(c.relay.failsafe);
    r["failsafeMinutes"] = c.relay.failsafeMinutes;
    JsonArray chans = r["channels"].to<JsonArray>();
    for (const RelayChannel& ch : c.relay.channels) {
        JsonObject o = chans.add<JsonObject>();
        o["name"] = ch.name;
        o["pin"] = ch.pin;
        o["powerOn"] = powerOnName(ch.powerOn);
        o["autoOffSeconds"] = ch.autoOffSeconds;
        o["pulseSeconds"] = ch.pulseSeconds;
        o["maxOnMinutes"] = ch.maxOnMinutes;
    }

    JsonObject b = doc["button"].to<JsonObject>();
    b["enabled"] = c.button.enabled;
    b["pin"] = c.button.pin;
    b["relay"] = c.button.relay;
    b["action"] = kButtonActions[static_cast<size_t>(c.button.action) % 3];

    JsonObject l = doc["led"].to<JsonObject>();
    l["enabled"] = c.led.enabled;
    l["pin"] = c.led.pin;
    l["activeLow"] = c.led.activeLow;
    l["mode"] = kLedModes[static_cast<size_t>(c.led.mode) % 2];

    JsonObject m = doc["mqtt"].to<JsonObject>();
    m["enabled"] = c.mqtt.enabled;
    m["host"] = c.mqtt.host;
    m["port"] = c.mqtt.port;
    m["user"] = c.mqtt.user;
    putSecret(m, "password", c.mqtt.password, maskSecrets);
    m["baseTopic"] = c.mqtt.baseTopic;
    m["discovery"] = c.mqtt.discovery;
    m["discoveryPrefix"] = c.mqtt.discoveryPrefix;
    m["publishState"] = c.mqtt.publishState;
    m["publishEvents"] = c.mqtt.publishEvents;
    putSources(m, "eventSources", c.mqtt.eventSources);

    JsonObject p = doc["pnmt"].to<JsonObject>();
    p["enabled"] = c.pnmt.enabled;
    p["host"] = c.pnmt.host;
    p["port"] = c.pnmt.port;
    p["deviceId"] = c.pnmt.deviceId;
    p["suite"] = c.pnmt.suite == PnmtSuite::None ? "none" : "hmac-sha1-64";
    putSecret(p, "key", c.pnmt.key, maskSecrets);
    p["heartbeatSeconds"] = c.pnmt.heartbeatSeconds;
    p["requestAck"] = c.pnmt.requestAck;
    p["responseTimeoutMs"] = c.pnmt.responseTimeoutMs;
    p["allowCommands"] = c.pnmt.allowCommands;
    p["events"] = c.pnmt.events;
    p["eventChannel"] = c.pnmt.eventChannel;
    p["codeOn"] = c.pnmt.codeOn;
    p["codeOff"] = c.pnmt.codeOff;
    p["eventMessage"] = c.pnmt.eventMessage;
    putSources(p, "eventSources", c.pnmt.eventSources);
    p["eventRetryBaseSeconds"] = c.pnmt.eventRetryBaseSeconds;
    p["eventRetryMaxSeconds"] = c.pnmt.eventRetryMaxSeconds;
    p["eventRetryMinutes"] = c.pnmt.eventRetryMinutes;

    JsonObject h = doc["health"].to<JsonObject>();
    h["httpHeartbeatUrl"] = c.health.httpHeartbeatUrl;
    h["httpHeartbeatSeconds"] = c.health.httpHeartbeatSeconds;
    h["rebootAfterMinutes"] = c.health.rebootAfterMinutes;
}

bool hardwareChanged(const Config& a, const Config& b) {
    for (uint8_t i = 0; i < kMaxRelays; ++i) {
        if (a.relay.channels[i].pin != b.relay.channels[i].pin) {
            return true;
        }
    }
    return a.relay.driver != b.relay.driver || a.relay.count != b.relay.count ||
           a.relay.activeLow != b.relay.activeLow || a.relay.baud != b.relay.baud ||
           a.button.enabled != b.button.enabled || a.button.pin != b.button.pin || a.led.enabled != b.led.enabled ||
           a.led.pin != b.led.pin;
}

void configBegin() {
    if (!LittleFS.begin()) {
        LOGF("[config] LittleFS mount failed");
    }
    config = defaultConfig();
    if (loadFile(kPath, config)) {
        return;
    }
    config = defaultConfig();
    if (loadFile(kBackupPath, config)) {
        LOGF("[config] restored from backup");
        return;
    }
    config = defaultConfig();
    configSave();
}

bool configSave() {
    JsonDocument doc;
    configToJson(config, doc, false);

    File f = LittleFS.open(kTmpPath, "w");
    if (!f) {
        return false;
    }
    const bool ok = serializeJson(doc, f) > 0;
    f.close();
    if (!ok) {
        LittleFS.remove(kTmpPath);
        return false;
    }
    LittleFS.remove(kBackupPath);
    if (LittleFS.exists(kPath)) {
        LittleFS.rename(kPath, kBackupPath);
    }
    return LittleFS.rename(kTmpPath, kPath);
}

void configFactoryReset() {
    LittleFS.remove(kPath);
    LittleFS.remove(kBackupPath);
    config = defaultConfig();
}

bool stateRead(const char* path, uint32_t& value) {
    File f = LittleFS.open(path, "r");
    if (!f) {
        return false;
    }
    char buf[12] = {};
    f.readBytes(buf, sizeof(buf) - 1);
    f.close();
    char* end = nullptr;
    const unsigned long v = strtoul(buf, &end, 10);
    if (end == buf) {
        return false;
    }
    value = static_cast<uint32_t>(v);
    return true;
}

bool stateWrite(const char* path, uint32_t value) {
    File f = LittleFS.open(path, "w");
    if (!f) {
        return false;
    }
    const bool ok = f.print(value) > 0;
    f.close();
    return ok;
}

}  // namespace app
