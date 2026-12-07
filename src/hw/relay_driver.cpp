#include "relay_driver.h"

namespace hw {

namespace {

constexpr uint32_t kLcTechFirstRepeatMs = 2000;
constexpr uint32_t kLcTechRepeatMs = 60000;

RelayHw cfg;
uint8_t state = 0;
bool started = false;
uint32_t nextRepeatMs = 0;

void sendLcTech(uint8_t channel, bool on) {
    const uint8_t ch = static_cast<uint8_t>(channel + 1);
    const uint8_t v = on ? 1 : 0;
    const uint8_t frame[4] = {0xA0, ch, v, static_cast<uint8_t>(0xA0 + ch + v)};
    Serial.write(frame, sizeof(frame));
    Serial.flush();
    delay(5);  // some MCUs drop back-to-back frames
}

void writeGpio(uint8_t channel, bool on) {
    digitalWrite(cfg.pins[channel], (on != cfg.activeLow) ? HIGH : LOW);
}

}  // namespace

void relayDriverBegin(const RelayHw& hw, uint8_t onMask) {
    cfg = hw;
    if (cfg.type == RelayDriverType::Gpio && cfg.count > 2) {
        cfg.count = 2;
    }
    state = onMask;
    started = true;
    if (cfg.type == RelayDriverType::LcTech) {
        // TX only: GPIO3 (RX) stays free for a button.
        Serial.begin(cfg.baud, SERIAL_8N1, SERIAL_TX_ONLY);
        delay(10);
        for (uint8_t i = 0; i < cfg.count; ++i) {
            sendLcTech(i, onMask & (1u << i));
        }
        nextRepeatMs = millis() + kLcTechFirstRepeatMs;
        return;
    }
    for (uint8_t i = 0; i < cfg.count; ++i) {
        writeGpio(i, onMask & (1u << i));
        pinMode(cfg.pins[i], OUTPUT);
        writeGpio(i, onMask & (1u << i));
    }
}

void relayDriverWrite(uint8_t channel, bool on) {
    if (!started || channel >= cfg.count) {
        return;
    }
    if (on) {
        state |= static_cast<uint8_t>(1u << channel);
    } else {
        state &= static_cast<uint8_t>(~(1u << channel));
    }
    if (cfg.type == RelayDriverType::LcTech) {
        sendLcTech(channel, on);
    } else {
        writeGpio(channel, on);
    }
}

void relayDriverLoop() {
    if (started && cfg.type == RelayDriverType::LcTech && static_cast<int32_t>(millis() - nextRepeatMs) >= 0) {
        nextRepeatMs = millis() + kLcTechRepeatMs;
        for (uint8_t i = 0; i < cfg.count; ++i) {
            sendLcTech(i, state & (1u << i));
        }
    }
}

}  // namespace hw
