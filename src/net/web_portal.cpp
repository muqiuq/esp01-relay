#include "web_portal.h"

#include <ArduinoJson.h>
#include <DNSServer.h>
#include <ESP8266WebServer.h>
#include <ESP8266WiFi.h>
#include <LittleFS.h>

#include "app/app.h"
#include "app/commands.h"
#include "app/config.h"
#include "app/health.h"
#include "app/relay.h"
#include "hw/led.h"
#include "mqtt_service.h"
#include "pnmt_client.h"
#include "version.h"
#include "web/index_html.h"
#include "wifi_manager.h"

namespace net {

namespace {

constexpr const char* kRealm = "ESP-01 Relay";
constexpr uint32_t kSetupApSeconds = 300;

ESP8266WebServer server(80);
DNSServer dns;
bool dnsRunning = false;

bool uploadAuthorized = false;
String uploadError;

bool authorized() {
    const char* pw = app::config.web.password;
    if (!*pw || server.authenticate("admin", pw)) {
        return true;
    }
    server.requestAuthentication(BASIC_AUTH, kRealm);
    return false;
}

void sendJsonText(int code, const String& body) {
    server.sendHeader(F("Cache-Control"), F("no-store"));
    server.send(code, F("application/json"), body);
}

void sendJson(int code, const JsonDocument& doc) {
    String out;
    serializeJson(doc, out);
    sendJsonText(code, out);
}

void sendOk() {
    server.send(200, F("application/json"), F("{\"ok\":true}"));
}

void sendError(int code, const String& message, const String& field = "") {
    JsonDocument doc;
    doc["error"] = message;
    if (!field.isEmpty()) {
        doc["field"] = field;
    }
    sendJson(code, doc);
}

bool parseBody(JsonDocument& doc) {
    const DeserializationError err = deserializeJson(doc, server.arg("plain"));
    if (err) {
        sendError(400, String(F("invalid JSON: ")) + err.c_str());
        return false;
    }
    return true;
}

bool onSetupAp() {
    return wifiSetupApActive() && server.client().localIP() == WiFi.softAPIP();
}

void handleIndex() {
    if (!authorized()) {
        return;
    }
    server.sendHeader(F("Content-Encoding"), F("gzip"));
    server.sendHeader(F("Cache-Control"), F("no-store"));
    server.send_P(200, PSTR("text/html"), reinterpret_cast<const char*>(INDEX_HTML_GZ), INDEX_HTML_GZ_LEN);
}

void handleNotFound() {
    // Captive portal: send every unknown request from a setup AP client to the UI.
    if (onSetupAp() && !server.uri().startsWith("/api/")) {
        server.sendHeader(F("Location"), F("http://192.168.4.1/"));
        server.send(302, F("text/plain"), "");
        return;
    }
    sendError(404, F("not found"));
}

long agoSeconds(uint32_t ms) {
    return ms ? static_cast<long>((millis() - ms) / 1000) : -1;
}

const char* serialModeName() {
    switch (app::serialUse()) {
        case app::SerialUse::Full: return "full";
        case app::SerialUse::TxOnly: return "tx_only";
        default: return "off";
    }
}

void handleStatus() {
    if (!authorized()) {
        return;
    }
    JsonDocument doc;
    JsonObject dev = doc["device"].to<JsonObject>();
    dev["id"] = app::deviceId();
    dev["hostname"] = app::config.wifi.hostname;
    dev["firmware"] = FIRMWARE_VERSION;
    dev["build"] = __DATE__ " " __TIME__;
    dev["uptime"] = millis() / 1000;
    dev["heapFree"] = ESP.getFreeHeap();
    dev["heapMaxBlock"] = ESP.getMaxFreeBlockSize();
    dev["heapFrag"] = ESP.getHeapFragmentation();
    dev["sketchSize"] = ESP.getSketchSize();
    dev["sketchFree"] = ESP.getFreeSketchSpace();
    dev["flash"] = ESP.getFlashChipRealSize();
    FSInfo fs;
    if (LittleFS.info(fs)) {
        dev["fsUsed"] = fs.usedBytes;
        dev["fsTotal"] = fs.totalBytes;
    }
    dev["resetReason"] = ESP.getResetReason();
    dev["serial"] = serialModeName();
    dev["httpHeartbeat"] = app::heartbeatStatus().available;

    app::relayStateFill(doc["relay"].to<JsonObject>());

    JsonObject w = doc["wifi"].to<JsonObject>();
    w["state"] = wifiStateName();
    w["ssid"] = WiFi.SSID();
    w["rssi"] = WiFi.RSSI();
    w["ip"] = WiFi.localIP().toString();
    w["mac"] = WiFi.macAddress();
    w["gateway"] = WiFi.gatewayIP().toString();
    w["dns"] = WiFi.dnsIP().toString();
    w["apSsid"] = app::setupApSsid();
    w["apPassword"] = app::kSetupApPassword;
    w["apActive"] = wifiSetupApActive();
    w["apClients"] = WiFi.softAPgetStationNum();

    JsonObject m = doc["mqtt"].to<JsonObject>();
    m["enabled"] = app::config.mqtt.enabled;
    m["state"] = app::config.mqtt.enabled ? mqttStateName() : "disabled";
    m["connected"] = mqttConnected();
    m["host"] = app::config.mqtt.host;
    m["clientId"] = app::config.wifi.hostname;
    m["baseTopic"] = app::config.mqtt.baseTopic;

    const PnmtStats& ps = pnmtStats();
    JsonObject p = doc["pnmt"].to<JsonObject>();
    p["enabled"] = app::config.pnmt.enabled;
    p["state"] = pnmtStateName();
    p["problem"] = pnmtProblem();
    p["serverIp"] = ps.serverIp;
    p["fcnt"] = ps.fcnt;
    p["sent"] = ps.sent;
    p["answered"] = ps.answered;
    p["timeouts"] = ps.timeouts;
    p["rejected"] = ps.rejected;
    p["commands"] = ps.commands;
    p["lastAnswerAgo"] = agoSeconds(ps.lastAnswerMs);
    p["lastCommand"] = ps.lastCommand;
    p["lastCommandId"] = ps.lastCommandId;
    p["lastStatus"] = ps.lastStatus;
    p["lastReject"] = ps.lastReject;
    JsonArray evs = p["events"].to<JsonArray>();
    for (const PnmtEventInfo& e : pnmtPendingEvents()) {
        JsonObject eo = evs.add<JsonObject>();
        eo["ticket"] = e.ticket;
        eo["channel"] = e.channel;
        eo["code"] = e.code;
        eo["message"] = e.message;
        eo["state"] = pnmtEventStateName(e.state);
        eo["attempts"] = e.attempts;
        eo["nextRetryIn"] = e.nextRetryIn;
    }

    const app::HeartbeatStatus& hb = app::heartbeatStatus();
    JsonObject h = doc["heartbeat"].to<JsonObject>();
    h["available"] = hb.available;
    h["enabled"] = hb.enabled;
    h["ok"] = hb.ok;
    h["fails"] = hb.fails;
    h["lastAgo"] = agoSeconds(hb.lastMs);
    h["lastError"] = hb.lastError;

    doc["led"] = hw::ledStateName();
    sendJson(200, doc);
}

void handleGetConfig() {
    if (!authorized()) {
        return;
    }
    JsonDocument doc;
    app::configToJson(app::config, doc, true);
    sendJson(200, doc);
}

void handlePutConfig() {
    if (!authorized()) {
        return;
    }
    JsonDocument doc;
    if (!parseBody(doc)) {
        return;
    }
    String field;
    String error;
    const int code = app::updateConfig(doc.as<JsonVariantConst>(), field, error);
    doc.clear();
    if (code > 0) {
        sendError(code, error, field);
        return;
    }
    // -1: a hardware setting changed, the device restarts to apply it.
    sendJsonText(200, code < 0 ? F("{\"ok\":true,\"restart\":true}") : F("{\"ok\":true}"));
}

void handleWifiScan() {
    if (!authorized()) {
        return;
    }
    if (server.hasArg("start")) {
        WiFi.scanDelete();
        WiFi.scanNetworks(true, false);
        sendJsonText(200, F("{\"running\":true}"));
        return;
    }
    const int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) {
        sendJsonText(200, F("{\"running\":true}"));
        return;
    }
    JsonDocument doc;
    JsonArray arr = doc["networks"].to<JsonArray>();
    for (int i = 0; i < n; ++i) {
        JsonObject o = arr.add<JsonObject>();
        o["ssid"] = WiFi.SSID(i);
        o["rssi"] = WiFi.RSSI(i);
        o["secure"] = WiFi.encryptionType(i) != ENC_TYPE_NONE;
    }
    sendJson(200, doc);
}

void handleRelayGet() {
    if (!authorized()) {
        return;
    }
    String out;
    app::relayStateJson(out);
    sendJsonText(200, out);
}

void handleRelayPost() {
    if (!authorized()) {
        return;
    }
    const relaycore::Source src = server.arg("src") == "web" ? relaycore::Source::Web : relaycore::Source::Api;
    const String ch = server.hasArg("relay") ? "/" + server.arg("relay") : String();
    app::CommandResult r;
    if (server.hasArg("pulse")) {
        r = app::runCommand("cmd/pulse" + ch, server.arg("pulse"), src);
    } else if (server.hasArg("state")) {
        r = app::runCommand("cmd/relay" + ch, server.arg("state"), src);
    } else {
        sendError(400, F("use ?relay=<n>&state=on|off|toggle or ?relay=<n>&pulse=<seconds>"));
        return;
    }
    if (r.status) {
        sendError(400, r.result);
        return;
    }
    handleRelayGet();
}

void handleIdentify() {
    if (!authorized()) {
        return;
    }
    hw::ledIdentify(10000);
    sendOk();
}

void handleSetupAp() {
    if (!authorized()) {
        return;
    }
    wifiOpenSetupAp(kSetupApSeconds);
    sendOk();
}

void handleReboot() {
    if (!authorized()) {
        return;
    }
    sendOk();
    app::scheduleRestart(500, app::RestartReason::Command);
}

void handleFactoryReset() {
    if (!authorized()) {
        return;
    }
    app::configFactoryReset();
    sendOk();
    app::scheduleRestart(500, app::RestartReason::Command);
}

void handlePnmt() {
    if (!authorized()) {
        return;
    }
    const String action = server.arg("action");
    if (action == "heartbeat") {
        pnmtSendNow();
    } else if (action == "reset-counter") {
        pnmtResetCounter();
    } else {
        sendError(400, F("unknown action (heartbeat, reset-counter)"));
        return;
    }
    sendOk();
}

void handleOtaUpload() {
    HTTPUpload& up = server.upload();
    switch (up.status) {
        case UPLOAD_FILE_START: {
            const char* pw = app::config.web.password;
            uploadAuthorized = !*pw || server.authenticate("admin", pw);
            uploadError = "";
            if (uploadAuthorized) {
                const uint32_t space = (ESP.getFreeSketchSpace() - 0x1000) & 0xFFFFF000;
                if (!Update.begin(space)) {
                    uploadError = Update.getErrorString();
                }
            }
            break;
        }
        case UPLOAD_FILE_WRITE:
            if (uploadAuthorized && uploadError.isEmpty() &&
                Update.write(up.buf, up.currentSize) != up.currentSize) {
                uploadError = Update.getErrorString();
            }
            break;
        case UPLOAD_FILE_END:
            if (uploadAuthorized && uploadError.isEmpty() && !Update.end(true)) {
                uploadError = Update.getErrorString();
            }
            break;
        case UPLOAD_FILE_ABORTED:
            Update.end(false);
            uploadError = F("upload aborted");
            break;
    }
}

void handleOtaDone() {
    if (!uploadAuthorized) {
        server.requestAuthentication(BASIC_AUTH, kRealm);
        return;
    }
    if (!uploadError.isEmpty()) {
        sendError(400, uploadError);
        return;
    }
    sendOk();
    app::scheduleRestart(1000, app::RestartReason::Software);
}

}  // namespace

void webBegin() {
    server.on("/", HTTP_GET, handleIndex);
    server.on("/api/status", HTTP_GET, handleStatus);
    server.on("/api/config", HTTP_GET, handleGetConfig);
    server.on("/api/config", HTTP_PUT, handlePutConfig);
    server.on("/api/config", HTTP_POST, handlePutConfig);
    server.on("/api/wifi/scan", HTTP_GET, handleWifiScan);
    server.on("/api/relay", HTTP_GET, handleRelayGet);
    server.on("/api/relay", HTTP_POST, handleRelayPost);
    server.on("/api/identify", HTTP_POST, handleIdentify);
    server.on("/api/setup-ap", HTTP_POST, handleSetupAp);
    server.on("/api/pnmt", HTTP_POST, handlePnmt);
    server.on("/api/reboot", HTTP_POST, handleReboot);
    server.on("/api/factory-reset", HTTP_POST, handleFactoryReset);
    server.on("/api/ota", HTTP_POST, handleOtaDone, handleOtaUpload);
    server.onNotFound(handleNotFound);
    server.begin();
}

void webLoop() {
    const bool apActive = wifiSetupApActive();
    if (apActive && !dnsRunning) {
        dns.start(53, "*", IPAddress(192, 168, 4, 1));
        dnsRunning = true;
    } else if (!apActive && dnsRunning) {
        dns.stop();
        dnsRunning = false;
    }
    if (dnsRunning) {
        dns.processNextRequest();
    }
    server.handleClient();
}

}  // namespace net
