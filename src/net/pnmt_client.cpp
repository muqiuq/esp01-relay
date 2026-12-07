#include "pnmt_client.h"

#include <ESP8266WiFi.h>
#include <WiFiUdp.h>
#include <pnmt.h>
#include <relaycore.h>
#include <sha1.h>

#include "app/app.h"
#include "app/commands.h"
#include "app/config.h"
#include "app/log.h"
#include "app/relay.h"
#include "app/rtc_state.h"
#include "version.h"

namespace net {

namespace {

constexpr const char* kCounterPath = "/pnmt.cnt";
constexpr uint32_t kCounterBlock = 64;  // flash write every 64 uplinks (spec allows 16,384 ahead)
constexpr uint8_t kMaxRetransmissions = 2;
constexpr uint8_t kProblemAfter = 3;
constexpr size_t kMaxResult = 400;
constexpr uint32_t kResolveRetryMs = 30000;
constexpr uint32_t kDnsTimeoutMs = 1000;

// ---- Execute once: the last 8 CMD_IDs with their result, kept in RTC memory across software restarts ----

constexpr size_t kDedupeEntries = 8;
constexpr size_t kStoredResult = 20;
constexpr uint8_t kRecompute = 0xFF;  // result too long to store; read-only command, run again
constexpr uint32_t kRtcMagic = 0x504E4D54;  // "PNMT"

struct RtcEntry {
    uint8_t used;
    uint8_t id;
    uint8_t status;
    uint8_t len;
    char result[kStoredResult];
};

struct RtcTable {
    uint32_t magic;
    uint32_t node;  // hash of device id, server and key: CMD_IDs only mean something per node
    uint32_t head;
    RtcEntry entries[kDedupeEntries];
    uint32_t checksum;
};
static_assert(sizeof(RtcTable) <= app::kRtcPnmtBlocks * 4, "PNMT RTC table too large");
static_assert(sizeof(RtcTable) % 4 == 0, "RTC data must be whole blocks");

RtcTable rtc;

uint32_t rtcChecksum() {
    const auto* p = reinterpret_cast<const uint8_t*>(&rtc);
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < offsetof(RtcTable, checksum); ++i) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

void rtcStoreTable() {
    rtc.checksum = rtcChecksum();
    ESP.rtcUserMemoryWrite(app::kRtcPnmtOffset, reinterpret_cast<uint32_t*>(&rtc), sizeof(rtc));
}

void rtcReset(uint32_t node) {
    memset(&rtc, 0, sizeof(rtc));
    rtc.magic = kRtcMagic;
    rtc.node = node;
    rtcStoreTable();
}

void rtcInit() {
    const bool ok = !app::coldBoot() &&
                    ESP.rtcUserMemoryRead(app::kRtcPnmtOffset, reinterpret_cast<uint32_t*>(&rtc), sizeof(rtc)) &&
                    rtc.magic == kRtcMagic && rtc.checksum == rtcChecksum();
    if (!ok) {
        rtcReset(0);
    }
}

uint32_t nodeHash(const app::PnmtConfig& c) {
    uint32_t h = 2166136261u;
    auto mix = [&h](const void* data, size_t n) {
        const auto* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < n; ++i) {
            h = (h ^ p[i]) * 16777619u;
        }
    };
    mix(&c.deviceId, sizeof(c.deviceId));
    mix(c.host, strlen(c.host));
    mix(&c.port, sizeof(c.port));
    mix(c.key, strlen(c.key));
    const uint8_t suite = static_cast<uint8_t>(c.suite);
    mix(&suite, 1);
    return h;
}

const RtcEntry* rtcFind(uint8_t id) {
    for (const RtcEntry& e : rtc.entries) {
        if (e.used && e.id == id) {
            return &e;
        }
    }
    return nullptr;
}

void rtcUpdate(RtcEntry& e, uint8_t id, uint8_t status, const String& result, bool readOnly) {
    e.id = id;
    e.status = status;
    if (result.length() > kStoredResult && readOnly) {
        e.len = kRecompute;
    } else {
        const size_t n = relaycore::utf8Cut(result.c_str(), result.length(), kStoredResult);
        e.len = static_cast<uint8_t>(n);
        memcpy(e.result, result.c_str(), n);
    }
    rtcStoreTable();
}

RtcEntry* rtcStore(uint8_t id, uint8_t status, const String& result, bool readOnly) {
    RtcEntry& e = rtc.entries[rtc.head % kDedupeEntries];
    rtc.head = (rtc.head + 1) % kDedupeEntries;
    e.used = 1;
    rtcUpdate(e, id, status, result, readOnly);
    return &e;
}

// ---- Protocol state ----

struct Exchange {
    uint8_t buf[pnmt::kMaxDatagram];
    size_t len = 0;
    uint32_t fcnt = 0;
    bool ack = false;
    pnmt::Type type = pnmt::Type::Heartbeat;
    uint8_t retries = 0;
    uint32_t sentMs = 0;
    uint32_t ticket = 0;  // EVENT only
};

// ---- EVENT queue ----

constexpr size_t kMaxActiveEvents = 4;
constexpr size_t kMaxEvents = 6;
constexpr uint32_t kKeepFinishedMs = 300000;
constexpr size_t kMaxEventMessage = 128;

struct Event {
    uint32_t ticket = 0;
    uint8_t channel = 0;
    uint16_t code = 0;
    String message;
    PnmtEventState state = PnmtEventState::Pending;
    uint16_t attempts = 0;
    uint32_t firstMs = 0;
    uint32_t nextMs = 0;
    uint32_t finishedMs = 0;
};

std::vector<Event> events;
uint32_t nextTicket = 1;

bool active(const Event& e) {
    return e.state == PnmtEventState::Pending || e.state == PnmtEventState::Retrying;
}

void finishEvent(Event& e, PnmtEventState state) {
    e.state = state;
    e.finishedMs = millis();
}

Event* findEvent(uint32_t ticket) {
    for (Event& e : events) {
        if (e.ticket == ticket) {
            return &e;
        }
    }
    return nullptr;
}

void pruneEvents() {
    const uint32_t now = millis();
    for (auto it = events.begin(); it != events.end();) {
        if (!active(*it) && now - it->finishedMs > kKeepFinishedMs) {
            it = events.erase(it);
        } else {
            ++it;
        }
    }
    while (events.size() >= kMaxEvents) {
        auto oldest = events.end();
        for (auto it = events.begin(); it != events.end(); ++it) {
            if (!active(*it)) {
                oldest = it;
                break;
            }
        }
        if (oldest == events.end()) {
            break;
        }
        events.erase(oldest);
    }
}

// Events that never got out (no WiFi, BOOT unanswered) also expire after eventRetryMinutes.
void expireEvents() {
    const uint32_t limitMs = app::config.pnmt.eventRetryMinutes * 60000UL;
    if (!limitMs) {
        return;
    }
    const uint32_t now = millis();
    for (Event& e : events) {
        if (active(e) && now - e.firstMs >= limitMs) {
            finishEvent(e, PnmtEventState::GaveUp);
            LOGF("[pnmt] event #%u gave up", e.ticket);
        }
    }
}

Event* dueEvent() {
    const uint32_t now = millis();
    for (Event& e : events) {
        if (e.state == PnmtEventState::Pending ||
            (e.state == PnmtEventState::Retrying && static_cast<int32_t>(now - e.nextMs) >= 0)) {
            return &e;
        }
    }
    return nullptr;
}

void eventAnswered(uint32_t ticket) {
    Event* e = findEvent(ticket);
    if (e && active(*e)) {
        finishEvent(*e, PnmtEventState::Acked);
    }
}

void eventTimedOut(uint32_t ticket) {
    Event* e = findEvent(ticket);
    if (!e || !active(*e)) {
        return;
    }
    const auto& c = app::config.pnmt;
    const uint32_t now = millis();
    if (c.eventRetryMinutes && now - e->firstMs >= c.eventRetryMinutes * 60000UL) {
        finishEvent(*e, PnmtEventState::GaveUp);
        return;
    }
    uint32_t delayMs = relaycore::backoffSeconds(c.eventRetryBaseSeconds, c.eventRetryMaxSeconds, e->attempts) * 1000UL;
    delayMs = delayMs - delayMs / 10 + ESP.random() % (delayMs / 5 + 1);  // +-10 % jitter
    e->state = PnmtEventState::Retrying;
    e->nextMs = now + delayMs;
}

WiFiUDP udp;
bool udpStarted = false;
uint16_t localPort = 0;
pnmt::Node node;
bool configValid = false;
IPAddress serverIp;
bool resolved = false;
uint32_t lastResolveMs = 0;
bool resolveTried = false;
uint32_t nextFcnt = 1;
uint32_t reservedUntil = 1;
bool bootPending = true;
bool sendNow = false;
uint32_t nextHeartbeatMs = 0;
bool waiting = false;
Exchange ex;
uint8_t failures = 0;
bool restartAfter = false;
PnmtStats stats;

// Block reservation (spec section 6): the stored value is always above every counter used, so a
// restart skips at most 64 values and never reuses one.
void reserveCounters() {
    reservedUntil = nextFcnt + kCounterBlock;
    if (!app::stateWrite(kCounterPath, reservedUntil)) {
        LOGF("[pnmt] cannot store the frame counter");
    }
}

uint32_t takeCounter() {
    const uint32_t f = nextFcnt++;
    if (nextFcnt >= reservedUntil) {
        reserveCounters();
    }
    stats.fcnt = nextFcnt;
    return f;
}

void transmit() {
    udp.beginPacket(serverIp, app::config.pnmt.port);
    udp.write(ex.buf, ex.len);
    udp.endPacket();
    ex.sentMs = millis();
}

void startUplink(pnmt::Type type, const uint8_t* payload = nullptr, size_t payloadLen = 0, uint8_t cmdId = 0,
                 uint8_t status = 0) {
    const uint32_t f = takeCounter();
    const bool ack = type != pnmt::Type::Heartbeat || app::config.pnmt.requestAck;
    size_t len = 0;
    switch (type) {
        case pnmt::Type::Boot: {
            // e.g. "1.0.0 relays 10" (relay 1 on, relay 2 off)
            char info[24] = FIRMWARE_VERSION " relays ";
            size_t n = strlen(info);
            for (uint8_t i = 0; i < app::relayCount() && n + 1 < sizeof(info); ++i) {
                info[n++] = app::relayIsOn(i) ? '1' : '0';
            }
            info[n] = '\0';
            len = pnmt::buildBoot(node, f, ack, app::bootReasonCode(), info, ex.buf, sizeof(ex.buf));
            break;
        }
        case pnmt::Type::CmdResult:
            len = pnmt::buildCmdResult(node, f, ack, cmdId, status, payload, payloadLen, ex.buf, sizeof(ex.buf));
            break;
        case pnmt::Type::Event:
            // cmdId carries the channel; the code comes in the first two payload bytes.
            len = pnmt::buildEvent(node, f, ack, cmdId, static_cast<uint16_t>((payload[0] << 8) | payload[1]),
                                   payload + 2, payloadLen - 2, ex.buf, sizeof(ex.buf));
            break;
        default:
            len = pnmt::buildHeartbeat(node, f, ack, ex.buf, sizeof(ex.buf));
            break;
    }
    if (len == 0) {
        LOGF("[pnmt] cannot build uplink");
        return;
    }
    ex.len = len;
    ex.fcnt = f;
    ex.ack = ack;
    ex.type = type;
    ex.retries = 0;
    ex.ticket = 0;
    transmit();
    waiting = true;
    sendNow = false;
    ++stats.sent;
    stats.lastUplinkMs = millis();
    nextHeartbeatMs = millis() + app::config.pnmt.heartbeatSeconds * 1000UL;
}

void handleCommand(const pnmt::Downlink& d) {
    uint8_t status = pnmt::kStatusOk;
    String result;
    bool restart = false;
    const RtcEntry* prev = rtcFind(d.cmdId);

    if (prev && prev->len != kRecompute) {
        // Repeat of an executed command: answer with the stored result, do not run it again.
        status = prev->status;
        result.concat(prev->result, prev->len);
    } else if (!app::config.pnmt.allowCommands) {
        status = pnmt::kStatusCommandsDisabled;
        result = F("commands disabled");
    } else if (!pnmt::isValidUtf8(d.command, d.commandLen)) {
        status = pnmt::kStatusUnknownCommand;
        result = F("not UTF-8 text");
    } else {
        String text;
        text.concat(reinterpret_cast<const char*>(d.command), d.commandLen);
        String path;
        String arg;
        app::splitCommand(text, path, arg);
        const bool readOnly = path.startsWith("get/") || path == "ping";
        if (prev && !readOnly) {
            // Only read-only commands are recomputed; anything else must not run twice.
            status = prev->status;
            result = "OK";
        } else {
            // A command that crashes the device must not run again after the restart: store a
            // provisional "failed" entry first and replace it with the real result.
            RtcEntry* entry = nullptr;
            if (!prev && !readOnly) {
                entry = rtcStore(d.cmdId, pnmt::kStatusFailed, F("failed: restarted"), false);
            }
            const app::CommandResult r = app::runCommand(path, arg, relaycore::Source::Pnmt);
            status = r.status;
            result = app::utf8Truncate(r.result, kMaxResult);
            restart = r.restart;
            if (!prev) {
                ++stats.commands;
                if (entry) {
                    rtcUpdate(*entry, d.cmdId, status, result, readOnly);
                } else {
                    rtcStore(d.cmdId, status, result, readOnly);
                }
            }
        }
        stats.lastCommand = app::utf8Truncate(text, 48);
    }
    stats.lastCommandId = d.cmdId;
    stats.lastStatus = status;
    if (restart) {
        restartAfter = true;
    }
    startUplink(pnmt::Type::CmdResult, reinterpret_cast<const uint8_t*>(result.c_str()), result.length(), d.cmdId,
                status);
}

void finishExchange() {
    waiting = false;
    if (restartAfter) {
        app::restartNow(app::RestartReason::Command);
    }
}

bool handleDatagram(const uint8_t* in, size_t len) {
    pnmt::Downlink d;
    const pnmt::ParseResult r = pnmt::parseDownlink(node, ex.fcnt, in, len, d);
    if (r != pnmt::ParseResult::Ok) {
        ++stats.rejected;
        stats.lastReject = pnmt::parseResultName(r);
        return false;
    }
    ++stats.answered;
    stats.lastAnswerMs = millis();
    failures = 0;
    if (ex.type == pnmt::Type::Boot) {
        bootPending = false;
    }
    if (ex.type == pnmt::Type::Event) {
        eventAnswered(ex.ticket);
    }
    waiting = false;
    if (d.type == pnmt::Type::Command) {
        handleCommand(d);  // its CMD_RESULT opens the next slot
        return true;
    }
    if (d.more) {
        sendNow = true;  // fetch the next queued command
    }
    finishExchange();
    return true;
}

void pollResponse() {
    uint8_t in[pnmt::kMaxDatagram + 4];
    // parsePacket() drops the rest of the previous datagram on the ESP8266.
    for (int size = udp.parsePacket(); size > 0; size = udp.parsePacket()) {
        const int len = udp.read(in, sizeof(in));
        const bool fromServer = udp.remoteIP() == serverIp && udp.remotePort() == app::config.pnmt.port;
        if (!fromServer || size > static_cast<int>(pnmt::kMaxDatagram) || len <= 0) {
            ++stats.rejected;
            stats.lastReject = fromServer ? "too long" : "other sender";
            continue;
        }
        if (waiting && handleDatagram(in, static_cast<size_t>(len))) {
            return;
        }
        if (!waiting) {
            ++stats.rejected;  // late or duplicate downlink: the slot is closed
            stats.lastReject = "no open slot";
        }
    }
    if (!waiting || millis() - ex.sentMs < app::config.pnmt.responseTimeoutMs) {
        return;
    }
    if (ex.ack && ex.retries < kMaxRetransmissions) {
        ++ex.retries;
        transmit();  // identical bytes, same counter (spec section 6)
        return;
    }
    if (ex.type == pnmt::Type::Event) {
        eventTimedOut(ex.ticket);
    }
    if (ex.ack) {
        ++stats.timeouts;
        if (failures < 255) {
            ++failures;
        }
    }
    finishExchange();
}

bool sendDueEvent() {
    uint8_t payload[2 + kMaxEventMessage];
    Event* e = dueEvent();
    if (!e) {
        return false;
    }
    ++e->attempts;
    e->nextMs = 0;
    const uint32_t ticket = e->ticket;
    payload[0] = static_cast<uint8_t>(e->code >> 8);
    payload[1] = static_cast<uint8_t>(e->code & 0xFF);
    const size_t n = relaycore::utf8Cut(e->message.c_str(), e->message.length(), kMaxEventMessage);
    memcpy(payload + 2, e->message.c_str(), n);
    startUplink(pnmt::Type::Event, payload, 2 + n, e->channel);
    ex.ticket = ticket;
    if (!waiting) {
        eventTimedOut(ticket);  // could not build the datagram
    }
    return true;
}

// DNS with a short timeout (blocks the loop for at most 1 s, retried every 30 s).
bool resolveServer() {
    if (resolved) {
        return true;
    }
    if (resolveTried && millis() - lastResolveMs < kResolveRetryMs) {
        return false;
    }
    resolveTried = true;
    lastResolveMs = millis();
    IPAddress ip;
    if (!ip.fromString(app::config.pnmt.host) &&
        WiFi.hostByName(app::config.pnmt.host, ip, kDnsTimeoutMs) != 1) {
        LOGF("[pnmt] cannot resolve %s", app::config.pnmt.host);
        return false;
    }
    serverIp = ip;
    resolved = true;
    stats.serverIp = ip.toString();
    return true;
}

}  // namespace

void pnmtBegin() {
    rtcInit();
    uint32_t stored = 1;
    nextFcnt = app::stateRead(kCounterPath, stored) && stored ? stored : 1;
    reserveCounters();
    stats.fcnt = nextFcnt;
    localPort = static_cast<uint16_t>(40000 + ESP.random() % 20000);
    pnmtConfigure();
}

void pnmtConfigure() {
    const auto& c = app::config.pnmt;
    node = pnmt::Node();
    node.deviceId = c.deviceId;
    node.hmac = pnmt::hmacSha1;
    node.suite = c.suite == app::PnmtSuite::None ? pnmt::Suite::None : pnmt::Suite::HmacSha1_64;
    bool keyOk = true;
    if (node.suite == pnmt::Suite::HmacSha1_64) {
        keyOk = pnmt::parseKeyHex(c.key, node.key);
    }
    configValid = c.enabled && c.host[0] && keyOk && pnmt::nodeValid(node);
    if (!configValid) {
        for (Event& e : events) {
            if (active(e)) {
                finishEvent(e, PnmtEventState::Disabled);
            }
        }
    }
    const uint32_t hash = nodeHash(c);
    if (rtc.node != hash) {
        rtcReset(hash);
    }
    resolved = false;
    resolveTried = false;
    waiting = false;
    failures = 0;
    nextHeartbeatMs = millis();
}

void pnmtLoop() {
    if (!app::config.pnmt.enabled || !configValid) {
        return;
    }
    static uint32_t lastExpireMs = 0;
    if (millis() - lastExpireMs > 1000) {
        lastExpireMs = millis();
        expireEvents();
    }
    if (WiFi.status() != WL_CONNECTED) {
        // A reboot command whose result cannot be delivered now: reboot anyway. PNMTD delivers the
        // command again and gets the stored result, without a second reboot.
        if (restartAfter) {
            app::restartNow(app::RestartReason::Command);
        }
        if (udpStarted) {
            udp.stop();
            udpStarted = false;
        }
        resolved = false;
        resolveTried = false;
        waiting = false;
        return;
    }
    if (!udpStarted) {
        udpStarted = udp.begin(localPort) == 1;
        if (!udpStarted) {
            return;
        }
    }
    if (!resolveServer()) {
        return;
    }
    if (waiting) {
        pollResponse();
        return;
    }
    // Drain anything that arrives outside an open slot.
    while (udp.parsePacket() > 0) {
        ++stats.rejected;
        stats.lastReject = "no open slot";
    }
    if (!bootPending && sendDueEvent()) {
        return;
    }
    if (static_cast<int32_t>(millis() - nextHeartbeatMs) >= 0 || sendNow) {
        startUplink(bootPending ? pnmt::Type::Boot : pnmt::Type::Heartbeat);
    }
}

void pnmtSendNow() {
    sendNow = true;
}

void pnmtResetCounter() {
    nextFcnt = 1;
    reserveCounters();
    stats.fcnt = nextFcnt;
}

const char* pnmtStateName() {
    if (!app::config.pnmt.enabled) {
        return "disabled";
    }
    if (!configValid) {
        return "invalid_config";
    }
    if (WiFi.status() != WL_CONNECTED) {
        return "waiting_wifi";
    }
    if (failures >= kProblemAfter) {
        return "no_answer";
    }
    return stats.lastAnswerMs ? "ok" : "starting";
}

bool pnmtProblem() {
    return app::config.pnmt.enabled && (!configValid || failures >= kProblemAfter);
}

bool pnmtHealthy() {
    return app::config.pnmt.enabled && configValid && stats.lastAnswerMs && failures < kProblemAfter &&
           WiFi.status() == WL_CONNECTED;
}

const PnmtStats& pnmtStats() {
    return stats;
}

const char* pnmtEventStateName(PnmtEventState s) {
    switch (s) {
        case PnmtEventState::Pending: return "pending";
        case PnmtEventState::Retrying: return "retrying";
        case PnmtEventState::Acked: return "acked";
        case PnmtEventState::GaveUp: return "gave_up";
        case PnmtEventState::Replaced: return "replaced";
        case PnmtEventState::Disabled: return "disabled";
        default: return "unknown";
    }
}

bool pnmtSendEvent(uint8_t channel, uint16_t code, const char* message, bool replaceSameChannel, uint32_t& ticket) {
    if (!app::config.pnmt.enabled || !configValid) {
        return false;
    }
    pruneEvents();
    size_t activeCount = 0;
    for (Event& e : events) {
        if (replaceSameChannel && active(e) && e.channel == channel) {
            finishEvent(e, PnmtEventState::Replaced);
        }
        activeCount += active(e) ? 1 : 0;
    }
    if (activeCount >= kMaxActiveEvents) {
        // Make room: the oldest retrying event gives up, otherwise the oldest pending one.
        Event* victim = nullptr;
        for (Event& e : events) {
            if (e.state == PnmtEventState::Retrying) {
                victim = &e;
                break;
            }
            if (!victim && active(e)) {
                victim = &e;
            }
        }
        if (victim) {
            finishEvent(*victim, PnmtEventState::GaveUp);
        }
    }
    pruneEvents();
    Event e;
    e.ticket = nextTicket++;
    e.channel = channel;
    e.code = code;
    e.message = message;
    e.firstMs = millis();
    events.push_back(e);
    ticket = e.ticket;
    return true;
}

std::vector<PnmtEventInfo> pnmtPendingEvents() {
    std::vector<PnmtEventInfo> out;
    const uint32_t now = millis();
    for (const Event& e : events) {
        if (!active(e)) {
            continue;
        }
        PnmtEventInfo i;
        i.ticket = e.ticket;
        i.channel = e.channel;
        i.code = e.code;
        i.message = e.message;
        i.state = e.state;
        i.attempts = e.attempts;
        i.nextRetryIn = e.state == PnmtEventState::Retrying ? static_cast<int32_t>(e.nextMs - now) / 1000 : -1;
        out.push_back(i);
    }
    return out;
}

}  // namespace net
