#pragma once

// PubSubClient in the main loop (no task on the ESP8266). Connect is bounded: DNS 1 s, TCP 2 s,
// reconnects with back-off 5 s .. 60 s.
#include <Arduino.h>

namespace net {

struct MqttSettings {
    String host;  // empty = off
    uint16_t port = 1883;
    String user;
    String password;
    String clientId;
    String baseTopic;
};

struct MqttMessage {
    String topic;
    String payload;
};

void mqttBegin();
// Applies new settings and forces a reconnect.
void mqttConfigure(const MqttSettings& settings);
void mqttLoop();
// Publishes now if connected; returns false otherwise (state topics are republished on connect).
bool mqttPublish(const String& topic, const String& payload, bool retain);
bool mqttPoll(MqttMessage& out);
bool mqttConnected();
const char* mqttStateName();
// Increments on every successful (re)connect.
uint32_t mqttConnectionCount();

}  // namespace net
