#pragma once

// Configuration model (docs/Plan.md section 8). Strings are fixed char arrays to avoid heap fragmentation;
// the limits are part of the validation. Stored as /config.json on LittleFS with /config.bak.json.
#include <Arduino.h>
#include <ArduinoJson.h>
#include <relaycore.h>

namespace app {

enum class RelayDriver : uint8_t { Gpio, LcTech };
enum class PowerOn : uint8_t { Off, On, Last };
enum class ButtonAction : uint8_t { Toggle, Pulse, None };
enum class LedMode : uint8_t { Relay, Off };
enum class PnmtSuite : uint8_t { None = 0, HmacSha1_64 = 11 };

struct WifiConfig {
    char ssid[33] = "";
    char password[65] = "";
    char hostname[33] = "";
    uint16_t setupApAfterMinutes = 3;
    bool rebootOnLoss = true;
    uint16_t rebootAfterMinutes = 5;
};

struct WebConfig {
    char password[65] = "";
};

// One relay channel. GPIO driver: its own pin; LC-Tech driver: channel number = index + 1.
struct RelayChannel {
    char name[25] = "Relay";
    uint8_t pin = 0;  // GPIO driver only
    PowerOn powerOn = PowerOn::Off;
    uint32_t autoOffSeconds = 0;
    uint16_t pulseSeconds = 1;
    uint16_t maxOnMinutes = 0;
};

constexpr uint8_t kMaxRelays = 4;
constexpr uint8_t kMaxGpioRelays = 2;  // GPIO0 and GPIO2

// Hardware and settings shared by all channels (docs/Plan.md 2 and 4.1).
struct RelayConfig {
    RelayDriver driver = RelayDriver::Gpio;
    uint8_t count = 1;           // 1-4 (GPIO driver: 1-2)
    bool activeLow = true;       // GPIO driver
    uint32_t baud = 115200;      // LC-Tech driver: 9600 or 115200, depends on the board
    relaycore::Failsafe failsafe = relaycore::Failsafe::None;
    uint16_t failsafeMinutes = 10;
    RelayChannel channels[kMaxRelays];
};

struct ButtonConfig {
    bool enabled = false;
    uint8_t pin = 3;
    uint8_t relay = 1;  // channel the button switches
    ButtonAction action = ButtonAction::Toggle;
};

struct LedConfig {
    bool enabled = true;
    uint8_t pin = 2;
    bool activeLow = true;
    LedMode mode = LedMode::Relay;
};

struct MqttConfig {
    bool enabled = false;
    char host[65] = "";
    uint16_t port = 1883;
    char user[65] = "";
    char password[65] = "";
    char baseTopic[65] = "";
    bool discovery = true;
    char discoveryPrefix[33] = "homeassistant";
    bool publishState = true;
    bool publishEvents = false;
    uint16_t eventSources = relaycore::kAllSources;
};

struct PnmtConfig {
    bool enabled = false;
    char host[65] = "";
    uint16_t port = 5028;
    uint32_t deviceId = 0;
    PnmtSuite suite = PnmtSuite::HmacSha1_64;
    char key[33] = "";  // 32 hex characters
    uint16_t heartbeatSeconds = 60;
    bool requestAck = true;
    uint16_t responseTimeoutMs = 2000;
    bool allowCommands = true;
    bool events = false;
    uint8_t eventChannel = 1;  // EVENT channel of relay 1; relay n uses eventChannel + n - 1
    uint16_t codeOn = 1001;
    uint16_t codeOff = 1000;
    char eventMessage[65] = "{state} by {source}";
    uint16_t eventSources = relaycore::kAllSources;
    uint16_t eventRetryBaseSeconds = 5;
    uint16_t eventRetryMaxSeconds = 300;
    uint16_t eventRetryMinutes = 30;  // 0 = until reboot
};

struct HealthConfig {
    char httpHeartbeatUrl[129] = "";
    uint16_t httpHeartbeatSeconds = 120;
    uint16_t rebootAfterMinutes = 20;  // 0 = off
};

struct Config {
    WifiConfig wifi;
    WebConfig web;
    RelayConfig relay;
    ButtonConfig button;
    LedConfig led;
    MqttConfig mqtt;
    PnmtConfig pnmt;
    HealthConfig health;
};

constexpr const char* kSetupApPassword = "King2025";
constexpr const char* kSecretMask = "********";

extern Config config;

Config defaultConfig();
// Checks a full config document before it is applied. Returns false with the offending field path.
bool configValidate(JsonVariantConst j, String& field, String& error);
// Applies a document on top of `c` (missing fields keep their value; masked secrets keep the stored one).
void configFromJson(JsonVariantConst j, Config& c);
void configToJson(const Config& c, JsonDocument& doc, bool maskSecrets);

void configBegin();
bool configSave();
void configFactoryReset();
// Settings that only take effect after a restart (pins, relay driver, polarity, serial use).
bool hardwareChanged(const Config& a, const Config& b);

// Lowercase last three MAC bytes, e.g. "a1b2c3".
const char* deviceId();
// "ESP01-Relay-a1b2c3"
const char* setupApSsid();

const char* relayDriverName(RelayDriver d);
const char* powerOnName(PowerOn p);
const char* failsafeName(relaycore::Failsafe f);

// Small persistent values next to the config, kept by factory reset and config import.
bool stateRead(const char* path, uint32_t& value);
bool stateWrite(const char* path, uint32_t value);

}  // namespace app
