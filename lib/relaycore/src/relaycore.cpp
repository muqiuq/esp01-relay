#include "relaycore.h"

#include <ctype.h>
#include <string.h>

namespace relaycore {

namespace {

const char* const kSourceNames[kSourceCount] = {"web",  "api",  "mqtt",  "pnmt",    "button",
                                                "cli",  "boot", "timer", "failsafe"};

bool due(uint32_t now, uint32_t at) {
    return static_cast<int32_t>(now - at) >= 0;
}

// Trimmed view of s.
void trim(const char*& s, size_t& n) {
    n = strlen(s);
    while (n && isspace(static_cast<unsigned char>(*s))) {
        ++s;
        --n;
    }
    while (n && isspace(static_cast<unsigned char>(s[n - 1]))) {
        --n;
    }
}

bool equalsIgnoreCase(const char* s, size_t n, const char* word) {
    const size_t wn = strlen(word);
    if (n != wn) {
        return false;
    }
    for (size_t i = 0; i < n; ++i) {
        if (tolower(static_cast<unsigned char>(s[i])) != word[i]) {
            return false;
        }
    }
    return true;
}

}  // namespace

const char* sourceName(Source s) {
    const auto i = static_cast<size_t>(s);
    return i < kSourceCount ? kSourceNames[i] : "?";
}

bool sourceFromName(const char* name, Source& out) {
    if (!name) {
        return false;
    }
    for (size_t i = 0; i < kSourceCount; ++i) {
        if (strcmp(name, kSourceNames[i]) == 0) {
            out = static_cast<Source>(i);
            return true;
        }
    }
    return false;
}

void RelayLogic::begin(bool on, uint32_t now) {
    on_ = on;
    pulse_ = false;
    offAtSet_ = false;
    lastChangeMs_ = now;
    lastSource_ = Source::Boot;
    onSinceMs_ = now;
    controlOkMs_ = now;
    failsafeActive_ = false;
    if (on && settings_.autoOffSeconds) {
        offAtMs_ = now + settings_.autoOffSeconds * 1000UL;
        offAtSet_ = true;
    }
}

void RelayLogic::apply(bool on, Source src, uint32_t now) {
    if (on_ && !on) {
        onMsTotal_ += now - onSinceMs_;
    }
    if (!on_ && on) {
        onSinceMs_ = now;
    }
    on_ = on;
    lastSource_ = src;
    lastChangeMs_ = now;
    ++switches_;
}

bool RelayLogic::set(bool on, Source src, uint32_t now) {
    pulse_ = false;
    offAtSet_ = false;
    if (on && settings_.autoOffSeconds) {
        offAtMs_ = now + settings_.autoOffSeconds * 1000UL;
        offAtSet_ = true;
    }
    if (on == on_) {
        return false;
    }
    apply(on, src, now);
    return true;
}

bool RelayLogic::toggle(Source src, uint32_t now) {
    return set(!on_, src, now);
}

bool RelayLogic::pulse(uint32_t seconds, Source src, uint32_t now) {
    if (seconds == 0) {
        return false;
    }
    pulse_ = true;
    offAtMs_ = now + seconds * 1000UL;
    offAtSet_ = true;
    if (on_) {
        return false;
    }
    apply(true, src, now);
    return true;
}

Change RelayLogic::tick(uint32_t now, bool controlOk) {
    Change c;
    if (on_ && offAtSet_ && due(now, offAtMs_)) {
        offAtSet_ = false;
        pulse_ = false;
        apply(false, Source::Timer, now);
        c.changed = true;
        c.on = false;
        c.source = Source::Timer;
        return c;
    }
    if (on_ && settings_.maxOnMinutes && now - onSinceMs_ >= settings_.maxOnMinutes * 60000UL) {
        offAtSet_ = false;
        pulse_ = false;
        apply(false, Source::Timer, now);
        c.changed = true;
        c.on = false;
        c.source = Source::Timer;
        return c;
    }
    if (controlOk || settings_.failsafe == Failsafe::None) {
        controlOkMs_ = now;
        failsafeActive_ = false;
        return c;
    }
    // Forced once per outage; afterwards the relay can still be switched locally (web, button).
    if (!failsafeActive_ && now - controlOkMs_ >= settings_.failsafeMinutes * 60000UL) {
        failsafeActive_ = true;
        const bool target = settings_.failsafe == Failsafe::On;
        pulse_ = false;
        offAtSet_ = false;  // a failsafe "on" stays on (only maxOnMinutes still applies)
        if (on_ != target) {
            apply(target, Source::Failsafe, now);
            c.changed = true;
            c.on = target;
            c.source = Source::Failsafe;
        }
    }
    return c;
}

uint32_t RelayLogic::offInMs(uint32_t now) const {
    if (!on_ || !offAtSet_ || due(now, offAtMs_)) {
        return 0;
    }
    return offAtMs_ - now;
}

uint32_t RelayLogic::onSeconds(uint32_t now) const {
    uint64_t ms = onMsTotal_;
    if (on_) {
        ms += now - onSinceMs_;
    }
    return static_cast<uint32_t>(ms / 1000);
}

bool parseOp(const char* s, Op& out) {
    if (!s) {
        return false;
    }
    size_t n;
    trim(s, n);
    if (equalsIgnoreCase(s, n, "on") || equalsIgnoreCase(s, n, "1") || equalsIgnoreCase(s, n, "true")) {
        out = Op::On;
        return true;
    }
    if (equalsIgnoreCase(s, n, "off") || equalsIgnoreCase(s, n, "0") || equalsIgnoreCase(s, n, "false")) {
        out = Op::Off;
        return true;
    }
    if (equalsIgnoreCase(s, n, "toggle")) {
        out = Op::Toggle;
        return true;
    }
    return false;
}

const char* opName(Op op) {
    switch (op) {
        case Op::On: return "on";
        case Op::Off: return "off";
        default: return "toggle";
    }
}

bool parseChannelPath(const char* path, const char* prefix, uint8_t count, uint8_t& ch) {
    if (!path || !prefix) {
        return false;
    }
    const size_t n = strlen(prefix);
    if (strncmp(path, prefix, n) != 0) {
        return false;
    }
    const char* rest = path + n;
    if (*rest == '\0') {
        ch = 0;
        return count > 0;
    }
    uint32_t v = 0;
    if (*rest != '/' || !parseUint(rest + 1, 1, count, v) || rest[1] == ' ') {
        return false;
    }
    ch = static_cast<uint8_t>(v - 1);
    return true;
}

bool parseUint(const char* s, uint32_t lo, uint32_t hi, uint32_t& out) {
    if (!s) {
        return false;
    }
    size_t n;
    trim(s, n);
    if (n == 0 || n > 10) {
        return false;
    }
    uint64_t v = 0;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10 + static_cast<uint64_t>(s[i] - '0');
    }
    if (v < lo || v > hi) {
        return false;
    }
    out = static_cast<uint32_t>(v);
    return true;
}

size_t utf8Cut(const char* s, size_t len, size_t maxBytes) {
    if (len <= maxBytes) {
        return len;
    }
    size_t n = maxBytes;
    // Step back over continuation bytes (10xxxxxx) so the cut lands on a character boundary.
    while (n > 0 && (static_cast<uint8_t>(s[n]) & 0xC0) == 0x80) {
        --n;
    }
    return n;
}

size_t expandTemplate(const char* tpl, Lookup lookup, void* ctx, char* out, size_t cap) {
    if (!out || cap == 0) {
        return 0;
    }
    size_t o = 0;
    auto put = [&](const char* s, size_t n) {
        const size_t room = cap - 1 - o;
        const size_t take = utf8Cut(s, n, room);
        memcpy(out + o, s, take);
        o += take;
        return take == n;
    };
    const char* p = tpl ? tpl : "";
    while (*p) {
        if (*p == '{') {
            const char* end = strchr(p + 1, '}');
            if (end && end - p - 1 > 0 && end - p - 1 <= 16 && lookup) {
                const char* v = lookup(p + 1, static_cast<size_t>(end - p - 1), ctx);
                if (v) {
                    if (!put(v, strlen(v))) {
                        break;
                    }
                    p = end + 1;
                    continue;
                }
            }
        }
        // Copy one whole UTF-8 character.
        size_t n = 1;
        while (p[n] && (static_cast<uint8_t>(p[n]) & 0xC0) == 0x80) {
            ++n;
        }
        if (o + n > cap - 1) {
            break;
        }
        memcpy(out + o, p, n);
        o += n;
        p += n;
    }
    out[o] = '\0';
    return o;
}

uint32_t backoffSeconds(uint32_t baseSeconds, uint32_t maxSeconds, uint32_t attempt) {
    if (baseSeconds == 0) {
        baseSeconds = 1;
    }
    uint64_t d = baseSeconds;
    for (uint32_t i = 1; i < attempt && d < maxSeconds; ++i) {
        d *= 2;
    }
    return d > maxSeconds ? maxSeconds : static_cast<uint32_t>(d);
}

uint8_t powerCycleStep(uint8_t count, uint8_t needed, bool& trigger) {
    const uint8_t next = count >= 250 ? 250 : static_cast<uint8_t>(count + 1);
    trigger = needed > 0 && next >= needed;
    return trigger ? 0 : next;
}

}  // namespace relaycore
