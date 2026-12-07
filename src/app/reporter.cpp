#include "reporter.h"

#include <ESP8266WiFi.h>

#include "config.h"
#include "log.h"
#include "net/mqtt_service.h"
#include "net/pnmt_client.h"
#include "relay.h"

namespace app {

namespace {

struct Ctx {
    uint8_t ch;
    bool on;
    relaycore::Source src;
    char num[12];
};

bool is(const char* name, size_t n, const char* word) {
    return strlen(word) == n && strncmp(name, word, n) == 0;
}

const char* lookup(const char* name, size_t n, void* p) {
    Ctx& c = *static_cast<Ctx*>(p);
    if (is(name, n, "state")) {
        return c.on ? "on" : "off";
    }
    if (is(name, n, "source")) {
        return relaycore::sourceName(c.src);
    }
    if (is(name, n, "name")) {
        return config.relay.channels[c.ch].name;
    }
    if (is(name, n, "relay")) {
        snprintf(c.num, sizeof(c.num), "%u", c.ch + 1);
        return c.num;
    }
    if (is(name, n, "device")) {
        return config.wifi.hostname;
    }
    if (is(name, n, "id")) {
        return deviceId();
    }
    if (is(name, n, "ip")) {
        static char ip[16];
        strlcpy(ip, WiFi.localIP().toString().c_str(), sizeof(ip));
        return ip;
    }
    if (is(name, n, "rssi")) {
        snprintf(c.num, sizeof(c.num), "%d", WiFi.RSSI());
        return c.num;
    }
    if (is(name, n, "uptime")) {
        snprintf(c.num, sizeof(c.num), "%lu", static_cast<unsigned long>(millis() / 1000));
        return c.num;
    }
    if (is(name, n, "count")) {
        snprintf(c.num, sizeof(c.num), "%lu", static_cast<unsigned long>(relayLogic(c.ch).switches()));
        return c.num;
    }
    return nullptr;
}

String relayTopic(uint8_t ch, const char* leaf) {
    return String(config.mqtt.baseTopic) + "/relay/" + String(ch + 1) + "/" + leaf;
}

void publishState(uint8_t ch) {
    if (config.mqtt.enabled && config.mqtt.publishState && net::mqttConnected()) {
        net::mqttPublish(relayTopic(ch, "state"), relayIsOn(ch) ? "ON" : "OFF", true);
    }
}

}  // namespace

void reportMqttState() {
    for (uint8_t i = 0; i < relayCount(); ++i) {
        publishState(i);
    }
}

void reportChange(uint8_t ch, bool on, relaycore::Source src) {
    const uint16_t bit = relaycore::sourceBit(src);
    if (config.mqtt.enabled) {
        publishState(ch);
        if (config.mqtt.publishEvents && (config.mqtt.eventSources & bit) && net::mqttConnected()) {
            char payload[96];
            snprintf(payload, sizeof(payload), "{\"relay\":%u,\"state\":\"%s\",\"source\":\"%s\",\"count\":%lu}",
                     ch + 1, on ? "on" : "off", relaycore::sourceName(src),
                     static_cast<unsigned long>(relayLogic(ch).switches()));
            net::mqttPublish(relayTopic(ch, "event"), payload, false);
        }
    }
    if (config.pnmt.enabled && config.pnmt.events && (config.pnmt.eventSources & bit)) {
        Ctx ctx{ch, on, src, {}};
        char msg[128];
        relaycore::expandTemplate(config.pnmt.eventMessage, lookup, &ctx, msg, sizeof(msg));
        uint32_t ticket = 0;
        // Only the latest state matters: a newer change replaces a pending EVENT on the same channel.
        const uint8_t channel = static_cast<uint8_t>(config.pnmt.eventChannel + ch);
        if (!net::pnmtSendEvent(channel, on ? config.pnmt.codeOn : config.pnmt.codeOff, msg, true,
                                ticket)) {
            LOGF("[pnmt] event not queued (PNMT not ready)");
        }
    }
}

}  // namespace app
