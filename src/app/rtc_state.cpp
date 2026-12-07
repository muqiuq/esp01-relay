#include "rtc_state.h"

namespace app {

namespace {

constexpr uint32_t kMagic = 0x52454C59;  // "RELY"

struct Data {
    uint32_t magic;
    uint32_t restartMarker;
    uint8_t relayValid;
    uint8_t onMask;
    uint8_t driver;
    uint8_t count;
    uint8_t pin0;
    uint8_t pin1;
    uint8_t activeLow;
    uint8_t pad;
    uint32_t checksum;
};
static_assert(sizeof(Data) <= 4 * 4 + 4, "RTC block 0-4 overflow");
static_assert(sizeof(Data) % 4 == 0, "RTC data must be whole blocks");

Data data;

uint32_t checksum(const Data& d) {
    const auto* p = reinterpret_cast<const uint8_t*>(&d);
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < offsetof(Data, checksum); ++i) {
        h = (h ^ p[i]) * 16777619u;
    }
    return h;
}

void store() {
    data.magic = kMagic;
    data.checksum = checksum(data);
    ESP.rtcUserMemoryWrite(0, reinterpret_cast<uint32_t*>(&data), sizeof(data));
}

}  // namespace

void rtcBegin(bool coldBoot) {
    const bool ok = !coldBoot && ESP.rtcUserMemoryRead(0, reinterpret_cast<uint32_t*>(&data), sizeof(data)) &&
                    data.magic == kMagic && data.checksum == checksum(data);
    if (!ok) {
        memset(&data, 0, sizeof(data));
        store();
    }
}

bool rtcRelay(RtcRelay& out) {
    if (!data.relayValid) {
        return false;
    }
    out.onMask = data.onMask;
    out.driver = data.driver;
    out.count = data.count;
    out.pins[0] = data.pin0;
    out.pins[1] = data.pin1;
    out.activeLow = data.activeLow;
    return true;
}

void rtcSetRelay(const RtcRelay& r) {
    if (data.relayValid && data.onMask == r.onMask && data.driver == r.driver && data.count == r.count &&
        data.pin0 == r.pins[0] && data.pin1 == r.pins[1] && data.activeLow == r.activeLow) {
        return;
    }
    data.relayValid = 1;
    data.onMask = r.onMask;
    data.driver = r.driver;
    data.count = r.count;
    data.pin0 = r.pins[0];
    data.pin1 = r.pins[1];
    data.activeLow = r.activeLow;
    store();
}

uint32_t rtcTakeRestartMarker() {
    const uint32_t m = data.restartMarker;
    if (m) {
        data.restartMarker = 0;
        store();
    }
    return m;
}

void rtcSetRestartMarker(uint32_t marker) {
    data.restartMarker = marker;
    store();
}

}  // namespace app
