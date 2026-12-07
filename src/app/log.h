#pragma once

// Serial log with format strings in flash (PSTR). Silent while the UART is used otherwise
// (LC-Tech relay driver, LED on TX).
#include <Arduino.h>

namespace app {

extern bool serialLog;
void logPrintf(PGM_P fmt, ...) __attribute__((format(printf, 1, 2)));

}  // namespace app

#define LOGF(fmt, ...) ::app::logPrintf(PSTR(fmt "\n"), ##__VA_ARGS__)
