// Tests for the hardware-independent parts. They run on a PC, not on the ESP32.
// From a Visual Studio developer prompt in the repository root:
//   cl /nologo /EHsc /std:c++17 /Iinclude /Fe:%TEMP%\gwtest.exe /Fo:%TEMP%\ test\host\test_logic.cpp && %TEMP%\gwtest.exe
#include <cstdio>
#include <string>
#include "lineReader.h"
#include "logText.h"
#include "recoveryPolicy.h"

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { failures++; printf("FAIL line %d: %s\n", __LINE__, #cond); } } while (0)

using A = RecoveryPolicy::Action;
static const uint32_t S = 1000, M = 60 * S;

// Step once per second until something other than a plain retry happens
static A runUntil(RecoveryPolicy &p, uint32_t &t, bool wifi, bool mqtt, A wanted, uint32_t limit) {
    for (uint32_t end = limit; end > 0; end -= S) {
        A a = p.step(t, wifi, mqtt);
        if (a == wanted) return a;
        t += S;
    }
    return A::None;
}

static void testRecovery(uint32_t t0) {
    { // normal start
        RecoveryPolicy p; p.start(t0, 0);
        CHECK(p.step(t0 + 1 * S, false, false) == A::None);
        CHECK(p.step(t0 + 3 * S, true, false) == A::MqttConnect);
        CHECK(p.step(t0 + 4 * S, true, true) == A::None);
        CHECK(!p.isStable(t0 + 10 * M));
        CHECK(p.isStable(t0 + 4 * S + 10 * M));
    }
    { // Wi-Fi never appears: retries, radio reset on the 4th try, reboot at 5 minutes
        RecoveryPolicy p; p.start(t0, 0);
        CHECK(p.step(t0 + 19 * S, false, false) == A::None);
        CHECK(p.step(t0 + 20 * S, false, false) == A::WifiRetry);
        CHECK(p.step(t0 + 40 * S, false, false) == A::WifiRetry);
        CHECK(p.step(t0 + 60 * S, false, false) == A::WifiReset);
        uint32_t t = t0 + 61 * S;
        CHECK(runUntil(p, t, false, false, A::RebootWifi, 10 * M) == A::RebootWifi);
        CHECK(t - t0 == 5 * M);
    }
    { // reboot limit doubles, capped at 8x
        for (uint32_t n = 0; n < 6; n++) {
            RecoveryPolicy p; p.start(t0, n);
            uint32_t t = t0;
            CHECK(runUntil(p, t, false, false, A::RebootWifi, 60 * M) == A::RebootWifi);
            CHECK(t - t0 == (5 * M << (n > 3 ? 3 : n)));
        }
    }
    { // Wi-Fi drops after working for a day: immediate retry, timer starts at the drop
        RecoveryPolicy p; p.start(t0, 0);
        p.step(t0 + S, true, false); p.step(t0 + 2 * S, true, true);
        uint32_t t = t0 + 24 * 60 * M;
        CHECK(p.step(t, true, true) == A::None);
        CHECK(p.step(t + S, false, false) == A::WifiRetry);
        CHECK(!p.isStable(t + S));
        uint32_t u = t + 2 * S;
        CHECK(runUntil(p, u, false, false, A::RebootWifi, 10 * M) == A::RebootWifi);
        CHECK(u - (t + S) == 5 * M);
    }
    { // broker down: retry every 10 s, one Wi-Fi reset at 5 minutes, reboot at 15 minutes
        RecoveryPolicy p; p.start(t0, 0);
        CHECK(p.step(t0, true, false) == A::MqttConnect);
        CHECK(p.step(t0 + 9 * S, true, false) == A::None);
        CHECK(p.step(t0 + 10 * S, true, false) == A::MqttConnect);
        uint32_t t = t0 + 11 * S;
        CHECK(runUntil(p, t, true, false, A::WifiReset, 10 * M) == A::WifiReset);
        CHECK(t - t0 == 5 * M);
        CHECK(p.step(t + S, false, false) == A::None);      // radio is restarting
        CHECK(p.step(t + 5 * S, true, false) == A::MqttConnect);
        t += 6 * S;
        int resets = 0; A a = A::None;
        while (a != A::RebootMqtt && t - t0 < 60 * M) { a = p.step(t, true, false); resets += a == A::WifiReset; t += S; }
        CHECK(a == A::RebootMqtt);
        CHECK(resets == 0);
        CHECK(t - S - t0 == 15 * M);
    }
    { // a long Wi-Fi outage must not count as an MQTT outage
        RecoveryPolicy p; p.start(t0, 3);
        for (uint32_t t = t0; t < t0 + 30 * M; t += S) p.step(t, false, false);
        CHECK(p.step(t0 + 30 * M, true, false) == A::MqttConnect);
        CHECK(p.step(t0 + 30 * M + 11 * S, true, false) == A::MqttConnect);
    }
    { // broker back after the Wi-Fi reset: a later outage gets the full time again
        RecoveryPolicy p; p.start(t0, 0);
        uint32_t t = t0;
        runUntil(p, t, true, false, A::WifiReset, 10 * M);
        p.step(t + 5 * S, true, false); p.step(t + 6 * S, true, true);
        uint32_t d = t + 7 * S;
        CHECK(runUntil(p, d, true, false, A::WifiReset, 10 * M) == A::WifiReset);
        CHECK(d - (t + 6 * S) == 5 * M);
    }
}

static void testLines() {
    LineReader<8> r; using R = LineReader<8>::Result;
    auto send = [&](const std::string &s) { R last = R::Pending; for (char c : s) last = r.feed(c); return last; };
    CHECK(send("abc\r\n") == R::Line && std::string(r.text()) == "abc");
    CHECK(send("\n") == R::Line && std::string(r.text()).empty());
    CHECK(send("1234567\n") == R::Line && std::string(r.text()) == "1234567"); // exactly fits
    CHECK(send("12345678\n") == R::TooLong);
    CHECK(send("ok\n") == R::Line && std::string(r.text()) == "ok");           // next one is intact
    CHECK(send("part") == R::Pending);
    CHECK(send("ial\n") == R::Line && std::string(r.text()) == "partial");
}

static void testEscape() {
    CHECK(jsonEscape("plain") == "plain");
    CHECK(jsonEscape("{\"a\":1}") == "{\\\"a\\\":1}");
    CHECK(jsonEscape("a\\b") == "a\\\\b");
    CHECK(jsonEscape("\\\"") == "\\\\\\\"");
    CHECK(jsonEscape("x\r\ny\tz") == "xy z");
    CHECK(jsonEscape("\xC3\x28\xFF") == "?(?");
    CHECK(isPermanentHttpError(400) && isPermanentHttpError(404));
    CHECK(!isPermanentHttpError(429) && !isPermanentHttpError(503) && !isPermanentHttpError(-1) && !isPermanentHttpError(200));
}

int main() {
    testRecovery(0);
    testRecovery(0xFFFFFFFFu - 2 * M); // millis() wraps around after 49 days
    testLines();
    testEscape();
    printf(failures ? "%d checks FAILED\n" : "all checks passed\n", failures);
    return failures ? 1 : 0;
}
