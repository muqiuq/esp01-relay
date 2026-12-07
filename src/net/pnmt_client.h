#pragma once

// PNMT-UDP v1 node (subset, docs/Plan.md 6.3): BOOT, HEARTBEAT and EVENT uplinks, COMMAND downlinks
// answered with CMD_RESULT. Non-blocking state machine in the main loop.
#include <Arduino.h>

#include <vector>

namespace net {

struct PnmtStats {
    uint32_t sent = 0;       // uplinks, without retransmissions
    uint32_t answered = 0;   // valid ACK / COMMAND downlinks
    uint32_t timeouts = 0;   // exchanges without the expected answer
    uint32_t rejected = 0;   // datagrams that failed validation
    uint32_t commands = 0;   // commands executed (repeats not counted)
    uint32_t fcnt = 0;       // next frame counter
    uint32_t lastAnswerMs = 0;
    uint32_t lastUplinkMs = 0;
    String lastCommand;
    uint8_t lastCommandId = 0;
    uint8_t lastStatus = 0;
    const char* lastReject = "";
    String serverIp;
};

enum class PnmtEventState : uint8_t { Pending, Retrying, Acked, GaveUp, Replaced, Disabled, Unknown };
const char* pnmtEventStateName(PnmtEventState s);

struct PnmtEventInfo {
    uint32_t ticket = 0;
    uint8_t channel = 0;
    uint16_t code = 0;
    String message;
    PnmtEventState state = PnmtEventState::Unknown;
    uint16_t attempts = 0;
    int32_t nextRetryIn = -1;  // seconds, -1 = not scheduled
};

void pnmtBegin();
// Re-reads app::config.pnmt (after a config save).
void pnmtConfigure();
void pnmtLoop();

// Sends a HEARTBEAT as soon as possible (fetches queued commands).
void pnmtSendNow();
// Starts the frame counter at 1 again (only after resetting the node's counter in the PNMT admin).
void pnmtResetCounter();

// disabled | invalid_config | waiting_wifi | starting | ok | no_answer
const char* pnmtStateName();
// True when enabled and the last exchanges got no answer, or the config is invalid.
bool pnmtProblem();
// Enabled, valid and answering: usable as a control channel (failsafe).
bool pnmtHealthy();
const PnmtStats& pnmtStats();

// Queues an EVENT (always sent with A = 1). Not acknowledged: retried as a new uplink with exponential
// back-off (pnmt.eventRetry*). `replaceSameChannel`: a pending EVENT on the same channel is dropped
// (state "replaced"). False if PNMT is disabled or misconfigured.
bool pnmtSendEvent(uint8_t channel, uint16_t code, const char* message, bool replaceSameChannel, uint32_t& ticket);
// Events that are still pending or retrying.
std::vector<PnmtEventInfo> pnmtPendingEvents();

}  // namespace net
