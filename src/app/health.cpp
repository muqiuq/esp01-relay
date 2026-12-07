#include "health.h"

#include <ESP8266WiFi.h>

#ifdef RELAY_HTTP_HEARTBEAT
#include <ArduinoJson.h>
#include <ESP8266HTTPClient.h>
#endif

#include "app.h"
#include "config.h"
#include "hw/led.h"
#include "log.h"
#include "net/mqtt_service.h"
#include "net/pnmt_client.h"
#include "net/wifi_manager.h"

namespace app {

namespace {

constexpr uint32_t kMqttGraceMs = 60000;
constexpr uint32_t kHeapMinBlock = 4096;
constexpr uint32_t kHeapLowMs = 60000;

HeartbeatStatus hb;
uint32_t mqttOkMs = 0;
uint32_t healthyMs = 0;
uint32_t lastWifiOkMs = 0;
uint32_t heapOkMs = 0;
uint32_t nextHeartbeatMs = 0;

#ifdef RELAY_HTTP_HEARTBEAT
// Blocking, bounded by short timeouts (connect 2 s, read 2 s); runs every httpHeartbeatSeconds.
void runHeartbeat() {
    String error;
    bool ok = false;
    WiFiClient client;
    HTTPClient http;
    http.setTimeout(2000);
    if (!http.begin(client, config.health.httpHeartbeatUrl)) {
        error = F("invalid URL");
    } else {
        const int code = http.GET();
        if (code == 200) {
            JsonDocument doc;
            const DeserializationError err = deserializeJson(doc, http.getString());
            ok = !err && doc["success"] == true;
            if (!ok) {
                error = F("response is not JSON with success = true");
            }
        } else {
            error = code > 0 ? "HTTP " + String(code) : HTTPClient::errorToString(code);
        }
        http.end();
    }
    hb.ok = ok;
    hb.lastMs = millis();
    hb.lastError = error;
    if (ok) {
        hb.fails = 0;
    } else if (hb.fails < 65535) {
        ++hb.fails;
    }
    LOGF("[health] heartbeat %s %s", ok ? "OK" : "failed:", error.c_str());
}
#endif

void maintainHeartbeat() {
#ifdef RELAY_HTTP_HEARTBEAT
    hb.available = true;
    hb.enabled = config.health.httpHeartbeatUrl[0] != '\0';
    if (!hb.enabled || WiFi.status() != WL_CONNECTED) {
        return;
    }
    if (static_cast<int32_t>(millis() - nextHeartbeatMs) >= 0) {
        nextHeartbeatMs = millis() + config.health.httpHeartbeatSeconds * 1000UL;
        runHeartbeat();
    }
#endif
}

void maintainWifiWatchdog() {
    const auto& w = config.wifi;
    // Someone using the setup AP must not be interrupted by a reboot.
    if (!w.rebootOnLoss || !w.ssid[0] || net::wifiState() == net::WifiState::Connected ||
        WiFi.softAPgetStationNum() > 0) {
        lastWifiOkMs = millis();
        return;
    }
    if (millis() - lastWifiOkMs > w.rebootAfterMinutes * 60000UL) {
        LOGF("[health] WiFi lost for %u min, rebooting", w.rebootAfterMinutes);
        restartNow(RestartReason::Software);
    }
}

// Fragmentation guard: the largest free block stays tiny -> TLS-free firmware still needs ~2-3 KB blocks
// for TCP and JSON, so restart before things fail in odd ways.
void maintainHeapGuard() {
    if (ESP.getMaxFreeBlockSize() >= kHeapMinBlock) {
        heapOkMs = millis();
    } else if (millis() - heapOkMs > kHeapLowMs) {
        LOGF("[health] heap fragmented (largest block %u), rebooting", ESP.getMaxFreeBlockSize());
        restartNow(RestartReason::Software);
    }
}

}  // namespace

void healthBegin() {
    mqttOkMs = millis();
    healthyMs = millis();
    lastWifiOkMs = millis();
    heapOkMs = millis();
    nextHeartbeatMs = millis() + 5000;
#ifdef RELAY_HTTP_HEARTBEAT
    hb.available = true;
#endif
}

void healthLoop() {
    maintainWifiWatchdog();
    maintainHeapGuard();
    maintainHeartbeat();

    const bool mqttOn = config.mqtt.enabled && config.mqtt.host[0];
    if (!mqttOn || net::mqttConnected()) {
        mqttOkMs = millis();
    }
    const bool hbFailing = hb.enabled && hb.fails > 0;
    const bool pnmtFailing = net::pnmtProblem();
    const bool mqttFailing = mqttOn && millis() - mqttOkMs > kMqttGraceMs;
    const size_t channels = hb.enabled + config.pnmt.enabled + mqttOn;
    const size_t failing = hbFailing + pnmtFailing + mqttFailing;

    // Reboot when every enabled channel has failed for health.rebootAfterMinutes.
    if (channels == 0 || failing < channels || WiFi.softAPgetStationNum() > 0) {
        healthyMs = millis();
    } else if (config.health.rebootAfterMinutes &&
               millis() - healthyMs > config.health.rebootAfterMinutes * 60000UL) {
        LOGF("[health] all health channels failed for %u min, rebooting", config.health.rebootAfterMinutes);
        restartNow(RestartReason::Software);
    }

    hw::LedSystem s = hw::LedSystem::Ready;
    if (net::wifiSetupApActive()) {
        s = hw::LedSystem::SetupAp;
    } else if (net::wifiState() != net::WifiState::Connected) {
        s = hw::LedSystem::NoWifi;
    } else if (failing > 0) {
        s = hw::LedSystem::HealthError;
    }
    hw::ledSetSystem(s);
}

const HeartbeatStatus& heartbeatStatus() {
    return hb;
}

const char* heartbeatStateName() {
    if (!hb.available) {
        return "unavailable";
    }
    if (!hb.enabled) {
        return "disabled";
    }
    if (!hb.lastMs) {
        return "starting";
    }
    return hb.ok ? "ok" : "failed";
}

}  // namespace app
