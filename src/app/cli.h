#pragma once

// Serial CLI (115200 baud, line based with echo). Only active when the UART is fully free
// (not with the LC-Tech driver, the LED on TX or the button on RX). -DRELAY_NO_CLI removes it.
namespace app {

void cliBegin();
void cliLoop();

}  // namespace app
