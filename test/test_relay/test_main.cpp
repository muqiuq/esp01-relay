// Host tests for lib/relaycore: pio test -e native
#include <relaycore.h>
#include <string.h>
#include <unity.h>

using relaycore::Change;
using relaycore::Failsafe;
using relaycore::Op;
using relaycore::RelayLogic;
using relaycore::Settings;
using relaycore::Source;

void setUp() {}
void tearDown() {}

namespace {

RelayLogic make(uint32_t autoOff = 0, uint32_t maxOn = 0, Failsafe fs = Failsafe::None, uint32_t fsMin = 10,
                bool on = false, uint32_t now = 1000) {
    Settings s;
    s.autoOffSeconds = autoOff;
    s.maxOnMinutes = maxOn;
    s.failsafe = fs;
    s.failsafeMinutes = fsMin;
    RelayLogic r;
    r.configure(s);
    r.begin(on, now);
    return r;
}

}  // namespace

static void test_set_and_toggle() {
    RelayLogic r = make();
    TEST_ASSERT_FALSE(r.on());
    TEST_ASSERT_TRUE(r.set(true, Source::Web, 2000));
    TEST_ASSERT_TRUE(r.on());
    TEST_ASSERT_EQUAL(Source::Web, r.lastSource());
    TEST_ASSERT_FALSE(r.set(true, Source::Mqtt, 2100));  // no change
    TEST_ASSERT_EQUAL(Source::Web, r.lastSource());
    TEST_ASSERT_TRUE(r.toggle(Source::Pnmt, 2200));
    TEST_ASSERT_FALSE(r.on());
    TEST_ASSERT_EQUAL(Source::Pnmt, r.lastSource());
    TEST_ASSERT_EQUAL_UINT32(2, r.switches());
    TEST_ASSERT_FALSE(r.tick(100000, true).changed);
}

static void test_pulse() {
    RelayLogic r = make();
    TEST_ASSERT_FALSE(r.pulse(0, Source::Api, 1000));
    TEST_ASSERT_TRUE(r.pulse(5, Source::Api, 1000));
    TEST_ASSERT_TRUE(r.on());
    TEST_ASSERT_TRUE(r.pulsing());
    TEST_ASSERT_EQUAL_UINT32(5000, r.offInMs(1000));
    TEST_ASSERT_FALSE(r.tick(5999, true).changed);
    const Change c = r.tick(6000, true);
    TEST_ASSERT_TRUE(c.changed);
    TEST_ASSERT_FALSE(c.on);
    TEST_ASSERT_EQUAL(Source::Timer, c.source);
    TEST_ASSERT_FALSE(r.on());
    TEST_ASSERT_FALSE(r.pulsing());
    TEST_ASSERT_EQUAL_UINT32(0, r.offInMs(6000));
}

static void test_pulse_while_on_and_explicit_cancel() {
    RelayLogic r = make();
    r.set(true, Source::Web, 1000);
    TEST_ASSERT_FALSE(r.pulse(3, Source::Mqtt, 2000));  // already on: no change, but scheduled off
    TEST_ASSERT_EQUAL_UINT32(3000, r.offInMs(2000));
    TEST_ASSERT_TRUE(r.tick(5000, true).changed);
    TEST_ASSERT_FALSE(r.on());

    r.pulse(10, Source::Web, 6000);
    TEST_ASSERT_FALSE(r.set(true, Source::Web, 7000));  // explicit on ends the pulse
    TEST_ASSERT_FALSE(r.pulsing());
    TEST_ASSERT_EQUAL_UINT32(0, r.offInMs(7000));
    TEST_ASSERT_FALSE(r.tick(20000, true).changed);
    TEST_ASSERT_TRUE(r.on());
}

static void test_auto_off() {
    RelayLogic r = make(60);
    r.set(true, Source::Mqtt, 1000);
    TEST_ASSERT_EQUAL_UINT32(60000, r.offInMs(1000));
    r.set(true, Source::Mqtt, 31000);  // "on" again restarts the timer
    TEST_ASSERT_EQUAL_UINT32(60000, r.offInMs(31000));
    TEST_ASSERT_FALSE(r.tick(90999, true).changed);
    TEST_ASSERT_TRUE(r.tick(91000, true).changed);
    TEST_ASSERT_FALSE(r.on());
}

static void test_auto_off_on_boot() {
    RelayLogic r = make(30, 0, Failsafe::None, 10, true, 500);
    TEST_ASSERT_TRUE(r.on());
    TEST_ASSERT_EQUAL_UINT32(30000, r.offInMs(500));
    TEST_ASSERT_TRUE(r.tick(30500, true).changed);
}

static void test_max_on() {
    RelayLogic r = make(0, 2);
    r.set(true, Source::Button, 1000);
    TEST_ASSERT_FALSE(r.tick(120999, true).changed);
    const Change c = r.tick(121000, true);
    TEST_ASSERT_TRUE(c.changed);
    TEST_ASSERT_EQUAL(Source::Timer, c.source);
    TEST_ASSERT_FALSE(r.on());
}

static void test_failsafe_off_once_per_outage() {
    RelayLogic r = make(0, 0, Failsafe::Off, 1);
    r.set(true, Source::Mqtt, 1000);
    TEST_ASSERT_FALSE(r.tick(30000, false).changed);
    const Change c = r.tick(61000, false);  // 60 s since the last ok tick at begin()
    TEST_ASSERT_TRUE(c.changed);
    TEST_ASSERT_FALSE(c.on);
    TEST_ASSERT_EQUAL(Source::Failsafe, c.source);
    TEST_ASSERT_TRUE(r.failsafeActive());
    // Switched on locally during the same outage: not forced off again.
    r.set(true, Source::Web, 62000);
    TEST_ASSERT_FALSE(r.tick(200000, false).changed);
    TEST_ASSERT_TRUE(r.on());
    // Control back: re-armed.
    TEST_ASSERT_FALSE(r.tick(201000, true).changed);
    TEST_ASSERT_FALSE(r.failsafeActive());
    TEST_ASSERT_TRUE(r.tick(261000, false).changed);
    TEST_ASSERT_FALSE(r.on());
}

static void test_failsafe_on_and_none() {
    RelayLogic r = make(0, 0, Failsafe::On, 1);
    const Change c = r.tick(61000, false);
    TEST_ASSERT_TRUE(c.changed);
    TEST_ASSERT_TRUE(c.on);
    RelayLogic n = make(0, 0, Failsafe::None, 1);
    TEST_ASSERT_FALSE(n.tick(1000000, false).changed);
    TEST_ASSERT_FALSE(n.failsafeActive());
}

static void test_failsafe_already_in_target_state() {
    RelayLogic r = make(0, 0, Failsafe::Off, 1);
    TEST_ASSERT_FALSE(r.tick(61000, false).changed);
    TEST_ASSERT_TRUE(r.failsafeActive());
}

static void test_clock_wrap() {
    const uint32_t start = 0xFFFFF000u;
    RelayLogic r = make(0, 0, Failsafe::None, 10, false, start);
    r.pulse(10, Source::Api, start);
    TEST_ASSERT_FALSE(r.tick(start + 9999, true).changed);
    TEST_ASSERT_TRUE(r.tick(start + 10000, true).changed);  // wraps past 0
    TEST_ASSERT_EQUAL_UINT32(10, r.onSeconds(start + 20000));
}

static void test_on_seconds() {
    RelayLogic r = make();
    r.set(true, Source::Web, 1000);
    TEST_ASSERT_EQUAL_UINT32(4, r.onSeconds(5000));
    r.set(false, Source::Web, 11000);
    r.set(true, Source::Web, 20000);
    TEST_ASSERT_EQUAL_UINT32(15, r.onSeconds(25000));
}

static void test_parse_op() {
    Op op;
    TEST_ASSERT_TRUE(relaycore::parseOp("on", op));
    TEST_ASSERT_EQUAL(Op::On, op);
    TEST_ASSERT_TRUE(relaycore::parseOp(" ON\n", op));
    TEST_ASSERT_EQUAL(Op::On, op);
    TEST_ASSERT_TRUE(relaycore::parseOp("1", op));
    TEST_ASSERT_EQUAL(Op::On, op);
    TEST_ASSERT_TRUE(relaycore::parseOp("true", op));
    TEST_ASSERT_EQUAL(Op::On, op);
    TEST_ASSERT_TRUE(relaycore::parseOp("Off", op));
    TEST_ASSERT_EQUAL(Op::Off, op);
    TEST_ASSERT_TRUE(relaycore::parseOp("0", op));
    TEST_ASSERT_EQUAL(Op::Off, op);
    TEST_ASSERT_TRUE(relaycore::parseOp("FALSE", op));
    TEST_ASSERT_EQUAL(Op::Off, op);
    TEST_ASSERT_TRUE(relaycore::parseOp("TOGGLE", op));
    TEST_ASSERT_EQUAL(Op::Toggle, op);
    TEST_ASSERT_FALSE(relaycore::parseOp("", op));
    TEST_ASSERT_FALSE(relaycore::parseOp("onn", op));
    TEST_ASSERT_FALSE(relaycore::parseOp("2", op));
    TEST_ASSERT_FALSE(relaycore::parseOp(nullptr, op));
}

static void test_parse_uint() {
    uint32_t v = 0;
    TEST_ASSERT_TRUE(relaycore::parseUint("5", 1, 3600, v));
    TEST_ASSERT_EQUAL_UINT32(5, v);
    TEST_ASSERT_TRUE(relaycore::parseUint(" 3600 ", 1, 3600, v));
    TEST_ASSERT_EQUAL_UINT32(3600, v);
    TEST_ASSERT_FALSE(relaycore::parseUint("0", 1, 3600, v));
    TEST_ASSERT_FALSE(relaycore::parseUint("3601", 1, 3600, v));
    TEST_ASSERT_FALSE(relaycore::parseUint("-1", 0, 10, v));
    TEST_ASSERT_FALSE(relaycore::parseUint("1.5", 0, 10, v));
    TEST_ASSERT_FALSE(relaycore::parseUint("", 0, 10, v));
    TEST_ASSERT_FALSE(relaycore::parseUint("99999999999", 0, 0xFFFFFFFFu, v));
}

static void test_parse_channel_path() {
    uint8_t ch = 9;
    TEST_ASSERT_TRUE(relaycore::parseChannelPath("cmd/relay", "cmd/relay", 2, ch));
    TEST_ASSERT_EQUAL_UINT8(0, ch);
    TEST_ASSERT_TRUE(relaycore::parseChannelPath("cmd/relay/2", "cmd/relay", 2, ch));
    TEST_ASSERT_EQUAL_UINT8(1, ch);
    TEST_ASSERT_FALSE(relaycore::parseChannelPath("cmd/relay/3", "cmd/relay", 2, ch));
    TEST_ASSERT_FALSE(relaycore::parseChannelPath("cmd/relay/0", "cmd/relay", 2, ch));
    TEST_ASSERT_FALSE(relaycore::parseChannelPath("cmd/relay/", "cmd/relay", 2, ch));
    TEST_ASSERT_FALSE(relaycore::parseChannelPath("cmd/relays", "cmd/relay", 2, ch));
    TEST_ASSERT_FALSE(relaycore::parseChannelPath("cmd/relay/ 1", "cmd/relay", 2, ch));
    TEST_ASSERT_FALSE(relaycore::parseChannelPath("cmd/pulse", "cmd/relay", 2, ch));
    TEST_ASSERT_TRUE(relaycore::parseChannelPath("cmd/pulse/4", "cmd/pulse", 4, ch));
    TEST_ASSERT_EQUAL_UINT8(3, ch);
}

static void test_sources() {
    relaycore::Source s;
    for (size_t i = 0; i < relaycore::kSourceCount; ++i) {
        const auto src = static_cast<Source>(i);
        TEST_ASSERT_TRUE(relaycore::sourceFromName(relaycore::sourceName(src), s));
        TEST_ASSERT_EQUAL(src, s);
    }
    TEST_ASSERT_FALSE(relaycore::sourceFromName("nope", s));
    TEST_ASSERT_EQUAL_HEX16(0x1FF, relaycore::kAllSources);
    TEST_ASSERT_EQUAL_HEX16(0x100, relaycore::sourceBit(Source::Failsafe));
}

static const char* lookup(const char* name, size_t n, void* ctx) {
    (void)ctx;
    if (n == 5 && strncmp(name, "state", n) == 0) {
        return "on";
    }
    if (n == 6 && strncmp(name, "source", n) == 0) {
        return "mqtt";
    }
    if (n == 4 && strncmp(name, "name", n) == 0) {
        return "Grün";
    }
    return nullptr;
}

static void test_template() {
    char out[64];
    TEST_ASSERT_EQUAL_UINT32(10, relaycore::expandTemplate("{state} by {source}", lookup, nullptr, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("on by mqtt", out);
    relaycore::expandTemplate("{nope} {state", lookup, nullptr, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("{nope} {state", out);
    relaycore::expandTemplate("{}{\"s\":\"{state}\"}", lookup, nullptr, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("{}{\"s\":\"on\"}", out);
    relaycore::expandTemplate(nullptr, lookup, nullptr, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("", out);
}

static void test_template_truncates_on_utf8_boundary() {
    char out[6];  // 5 bytes + NUL
    relaycore::expandTemplate("ab{name}", lookup, nullptr, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING("abGr", out);  // "ü" (2 bytes) would not fit completely
    char small[4];
    relaycore::expandTemplate("xyüz", lookup, nullptr, small, sizeof(small));
    TEST_ASSERT_EQUAL_STRING("xy", small);
}

static void test_backoff() {
    TEST_ASSERT_EQUAL_UINT32(5, relaycore::backoffSeconds(5, 300, 1));
    TEST_ASSERT_EQUAL_UINT32(10, relaycore::backoffSeconds(5, 300, 2));
    TEST_ASSERT_EQUAL_UINT32(40, relaycore::backoffSeconds(5, 300, 4));
    TEST_ASSERT_EQUAL_UINT32(300, relaycore::backoffSeconds(5, 300, 8));
    TEST_ASSERT_EQUAL_UINT32(300, relaycore::backoffSeconds(5, 300, 1000));
    TEST_ASSERT_EQUAL_UINT32(1, relaycore::backoffSeconds(0, 300, 1));
}

static void test_power_cycle() {
    bool trigger = false;
    uint8_t c = 0;
    c = relaycore::powerCycleStep(c, 4, trigger);
    TEST_ASSERT_FALSE(trigger);
    c = relaycore::powerCycleStep(c, 4, trigger);
    c = relaycore::powerCycleStep(c, 4, trigger);
    TEST_ASSERT_FALSE(trigger);
    TEST_ASSERT_EQUAL_UINT8(3, c);
    c = relaycore::powerCycleStep(c, 4, trigger);
    TEST_ASSERT_TRUE(trigger);
    TEST_ASSERT_EQUAL_UINT8(0, c);
    TEST_ASSERT_EQUAL_UINT8(250, relaycore::powerCycleStep(250, 0, trigger));
    TEST_ASSERT_FALSE(trigger);
}

static void test_utf8_cut() {
    const char* s = "aä";  // 61 C3 A4
    TEST_ASSERT_EQUAL_UINT32(3, relaycore::utf8Cut(s, 3, 10));
    TEST_ASSERT_EQUAL_UINT32(1, relaycore::utf8Cut(s, 3, 2));
    TEST_ASSERT_EQUAL_UINT32(3, relaycore::utf8Cut(s, 3, 3));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_set_and_toggle);
    RUN_TEST(test_pulse);
    RUN_TEST(test_pulse_while_on_and_explicit_cancel);
    RUN_TEST(test_auto_off);
    RUN_TEST(test_auto_off_on_boot);
    RUN_TEST(test_max_on);
    RUN_TEST(test_failsafe_off_once_per_outage);
    RUN_TEST(test_failsafe_on_and_none);
    RUN_TEST(test_failsafe_already_in_target_state);
    RUN_TEST(test_clock_wrap);
    RUN_TEST(test_on_seconds);
    RUN_TEST(test_parse_op);
    RUN_TEST(test_parse_uint);
    RUN_TEST(test_parse_channel_path);
    RUN_TEST(test_sources);
    RUN_TEST(test_template);
    RUN_TEST(test_template_truncates_on_utf8_boundary);
    RUN_TEST(test_backoff);
    RUN_TEST(test_power_cycle);
    RUN_TEST(test_utf8_cut);
    return UNITY_END();
}
