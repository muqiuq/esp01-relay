#include "log.h"

#include <stdarg.h>

namespace app {

bool serialLog = true;

void logPrintf(PGM_P fmt, ...) {
    if (!serialLog) {
        return;
    }
    char buf[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf_P(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    Serial.print(buf);
}

}  // namespace app
