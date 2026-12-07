#pragma once

// Relay outputs: GPIOs (ESP-01S relay v1.0: transistor on GPIO0, active low; DIY boards with GPIO0 + GPIO2)
// or the LC-Tech serial protocol (1/2/4-channel boards with an STC/STM8/N76E003 MCU on the UART):
// A0 <channel 1-4> <0|1> <A0 + channel + state>.
#include <Arduino.h>

namespace hw {

enum class RelayDriverType : uint8_t { Gpio = 0, LcTech = 1 };

struct RelayHw {
    RelayDriverType type = RelayDriverType::Gpio;
    uint8_t count = 1;
    uint8_t pins[2] = {0, 2};  // GPIO only
    bool activeLow = true;     // GPIO only
    uint32_t baud = 115200;    // LC-Tech only
};

// Drives all outputs to `onMask` (bit n = channel n+1) right away. For GPIO the level is written before
// the pin becomes an output, so there is no glitch to the other state.
void relayDriverBegin(const RelayHw& hw, uint8_t onMask);
// channel: 0-based
void relayDriverWrite(uint8_t channel, bool on);
// LC-Tech: repeats all channels now and then (the MCU may miss a frame right after power-on).
void relayDriverLoop();

}  // namespace hw
