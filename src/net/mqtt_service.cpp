#include "mqtt_service.h"

#include <ESP8266WiFi.h>
#include <PubSubClient.h>

#include "app/log.h"

namespace net {

namespace {

constexpr size_t kMaxInbound = 4;
constexpr uint32_t kRetryMinMs = 5000;
constexpr uint32_t kRetryMaxMs = 60000;
constexpr uint32_t kDnsTimeoutMs = 1000;
constexpr uint16_t kBufferSize = 768;

WiFiClient wifiClient;
PubSubClient client(wifiClient);
MqttSettings active;
bool settingsChanged = false;
MqttMessage inbound[kMaxInbound];
size_t inHead = 0;
size_t inCount = 0;
bool connected = false;
uint32_t connectionCount = 0;
int lastState = MQTT_DISCONNECTED;
uint32_t nextAttemptMs = 0;
uint32_t retryMs = kRetryMinMs;
bool dnsFailed = false;

void onMessage(char* topic, byte* payload, unsigned int length) {
    // Copied out: PubSubClient reuses its buffer, and a handler may publish.
    if (inCount == kMaxInbound) {
        inHead = (inHead + 1) % kMaxInbound;
        --inCount;
    }
    MqttMessage& m = inbound[(inHead + inCount) % kMaxInbound];
    m.topic = topic;
    m.payload = "";
    m.payload.concat(reinterpret_cast<const char*>(payload), length);
    ++inCount;
}

void connect() {
    IPAddress ip;
    if (!ip.fromString(active.host)) {
        if (WiFi.hostByName(active.host.c_str(), ip, kDnsTimeoutMs) != 1) {
            dnsFailed = true;
            lastState = MQTT_CONNECT_FAILED;
            return;
        }
    }
    dnsFailed = false;
    client.setServer(ip, active.port);
    const String willTopic = active.baseTopic + "/status";
    const char* user = active.user.isEmpty() ? nullptr : active.user.c_str();
    const char* pass = active.password.isEmpty() ? nullptr : active.password.c_str();
    if (!client.connect(active.clientId.c_str(), user, pass, willTopic.c_str(), 1, true, "offline")) {
        lastState = client.state();
        return;
    }
    client.publish(willTopic.c_str(), "online", true);
    client.subscribe((active.baseTopic + "/cmd/#").c_str());
    client.subscribe((active.baseTopic + "/relay/+/set").c_str());
    client.subscribe((active.baseTopic + "/relay/+/pulse").c_str());
    lastState = MQTT_CONNECTED;
    connected = true;
    retryMs = kRetryMinMs;
    ++connectionCount;
    LOGF("[mqtt] connected to %s:%u", active.host.c_str(), active.port);
}

}  // namespace

void mqttBegin() {
    client.setBufferSize(kBufferSize);
    client.setKeepAlive(30);
    client.setSocketTimeout(2);
    client.setCallback(onMessage);
    wifiClient.setTimeout(2000);
}

void mqttConfigure(const MqttSettings& settings) {
    active = settings;
    settingsChanged = true;
}

void mqttLoop() {
    if (settingsChanged) {
        settingsChanged = false;
        if (client.connected()) {
            client.disconnect();
        }
        connected = false;
        lastState = MQTT_DISCONNECTED;
        nextAttemptMs = millis();
        retryMs = kRetryMinMs;
    }
    if (active.host.isEmpty() || WiFi.status() != WL_CONNECTED) {
        if (connected) {
            client.disconnect();
        }
        connected = false;
        return;
    }
    if (client.connected()) {
        client.loop();
        return;
    }
    if (connected) {
        connected = false;
        lastState = client.state();
        LOGF("[mqtt] connection lost (%d)", lastState);
        nextAttemptMs = millis() + 1000;
    }
    if (static_cast<int32_t>(millis() - nextAttemptMs) >= 0) {
        connect();
        if (!connected) {
            nextAttemptMs = millis() + retryMs;
            retryMs = min<uint32_t>(retryMs * 2, kRetryMaxMs);
        }
    }
}

bool mqttPublish(const String& topic, const String& payload, bool retain) {
    if (!connected) {
        return false;
    }
    return client.publish(topic.c_str(), reinterpret_cast<const uint8_t*>(payload.c_str()), payload.length(),
                          retain);
}

bool mqttPoll(MqttMessage& out) {
    if (!inCount) {
        return false;
    }
    out = inbound[inHead];
    inbound[inHead].topic = String();
    inbound[inHead].payload = String();
    inHead = (inHead + 1) % kMaxInbound;
    --inCount;
    return true;
}

bool mqttConnected() {
    return connected;
}

const char* mqttStateName() {
    if (active.host.isEmpty()) {
        return "not configured";
    }
    if (connected) {
        return "connected";
    }
    if (WiFi.status() != WL_CONNECTED) {
        return "waiting_wifi";
    }
    if (dnsFailed) {
        return "dns failed";
    }
    switch (lastState) {
        case MQTT_CONNECTION_TIMEOUT: return "timeout";
        case MQTT_CONNECTION_LOST: return "connection lost";
        case MQTT_CONNECT_FAILED: return "connect failed";
        case MQTT_CONNECT_BAD_CREDENTIALS: return "bad credentials";
        case MQTT_CONNECT_UNAUTHORIZED: return "unauthorized";
        default: return "disconnected";
    }
}

uint32_t mqttConnectionCount() {
    return connectionCount;
}

}  // namespace net
