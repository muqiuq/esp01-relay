#include "wifi_manager.h"

#include <ESP8266WiFi.h>

#include "app/config.h"
#include "app/log.h"

namespace net {

namespace {

constexpr uint32_t kStaTryMs = 20000;
constexpr uint32_t kStaRetryMs = 60000;

WifiState state = WifiState::Idle;
uint32_t connectStartedMs = 0;
bool apUp = false;
uint32_t apUntilMs = 0;  // on-demand AP end, 0 = no end (fallback AP)
bool staTrying = false;
uint32_t staTryMs = 0;

void startAp() {
    if (!apUp) {
        WiFi.mode(WIFI_AP_STA);
        WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
        WiFi.softAP(app::setupApSsid(), app::kSetupApPassword);
        apUp = true;
        LOGF("[wifi] setup AP \"%s\" started, IP 192.168.4.1", app::setupApSsid());
    }
}

void stopAp() {
    if (apUp) {
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_STA);
        apUp = false;
        LOGF("[wifi] setup AP closed");
    }
    apUntilMs = 0;
}

void startStation() {
    WiFi.mode(apUp ? WIFI_AP_STA : WIFI_STA);
    WiFi.hostname(app::config.wifi.hostname);
    // Modem sleep makes the device miss incoming frames on some access points (no ping, web or UDP replies).
    WiFi.setSleepMode(WIFI_NONE_SLEEP);
    WiFi.setAutoReconnect(true);
    WiFi.begin(app::config.wifi.ssid, app::config.wifi.password);
    staTrying = true;
    staTryMs = millis();
    connectStartedMs = millis();
    state = WifiState::Connecting;
    LOGF("[wifi] connecting to \"%s\"", app::config.wifi.ssid);
}

// A station that keeps reconnecting hops channels and breaks the AP (clients get no DHCP lease).
// While the AP is up: pause the station while someone is connected, retry every 60 s otherwise.
void manageStationBesideAp() {
    if (!app::config.wifi.ssid[0]) {
        return;
    }
    if (WiFi.softAPgetStationNum() > 0) {
        if (staTrying) {
            WiFi.setAutoReconnect(false);
            WiFi.disconnect(false);
            staTrying = false;
            LOGF("[wifi] station paused while a setup AP client is connected");
        }
        staTryMs = millis();
        return;
    }
    if (staTrying && millis() - staTryMs > kStaTryMs) {
        WiFi.setAutoReconnect(false);
        WiFi.disconnect(false);
        staTrying = false;
        staTryMs = millis();
    } else if (!staTrying && millis() - staTryMs > kStaRetryMs) {
        WiFi.setAutoReconnect(true);
        WiFi.begin(app::config.wifi.ssid, app::config.wifi.password);
        staTrying = true;
        staTryMs = millis();
    }
}

void logConnected() {
    LOGF("[wifi] connected, IP %s, RSSI %d", WiFi.localIP().toString().c_str(), WiFi.RSSI());
}

}  // namespace

void wifiBegin() {
    WiFi.persistent(false);  // no flash writes for WiFi settings, the config file has them
    WiFi.setAutoConnect(false);
    if (!app::config.wifi.ssid[0]) {
        if (WiFi.status() == WL_CONNECTED) {
            WiFi.disconnect(false);
        }
        startAp();
        apUntilMs = 0;
        state = WifiState::AccessPoint;
    } else {
        startStation();
    }
}

void wifiLoop() {
    const bool connected = WiFi.status() == WL_CONNECTED;
    if (apUntilMs && static_cast<int32_t>(millis() - apUntilMs) >= 0 && WiFi.softAPgetStationNum() == 0) {
        stopAp();
        if (state == WifiState::AccessPoint && !connected) {
            if (app::config.wifi.ssid[0]) {
                startStation();
            } else {
                startAp();  // nothing configured: the fallback AP stays
            }
        }
    }
    switch (state) {
        case WifiState::Connecting:
            if (connected) {
                state = WifiState::Connected;
                logConnected();
            } else if (millis() - connectStartedMs > app::config.wifi.setupApAfterMinutes * 60000UL) {
                LOGF("[wifi] not connected for %u min, opening setup AP", app::config.wifi.setupApAfterMinutes);
                startAp();
                WiFi.setAutoReconnect(false);
                WiFi.disconnect(false);
                staTrying = false;
                staTryMs = millis();
                state = WifiState::AccessPoint;
            }
            break;
        case WifiState::AccessPoint:
            // Keep retrying the station in the background; drop a fallback AP once it connects.
            if (connected) {
                if (!apUntilMs) {
                    stopAp();
                }
                WiFi.setAutoReconnect(true);
                state = WifiState::Connected;
                logConnected();
            } else {
                manageStationBesideAp();
            }
            break;
        case WifiState::Connected:
            if (!connected) {
                LOGF("[wifi] connection lost");
                connectStartedMs = millis();
                state = WifiState::Connecting;
            }
            break;
        case WifiState::Idle:
            break;
    }
}

void wifiOpenSetupAp(uint32_t seconds) {
    startAp();
    apUntilMs = millis() + seconds * 1000UL;
    if (apUntilMs == 0) {
        apUntilMs = 1;
    }
}

bool wifiSetupApActive() {
    return apUp;
}

WifiState wifiState() {
    return state;
}

const char* wifiStateName() {
    switch (state) {
        case WifiState::Connecting: return "connecting";
        case WifiState::Connected: return "connected";
        case WifiState::AccessPoint: return "access_point";
        default: return "idle";
    }
}

}  // namespace net
