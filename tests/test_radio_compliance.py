"""Verify 868.96 MHz TX power, TX-config gate, FEM sequence, and persistent 61-bucket 0.1% duty-cycle."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
radio_cpp = (ROOT / "src/Radio.cpp").read_text(encoding="utf-8")


def extract_fn(signature: str) -> str:
    start = radio_cpp.index(signature)
    end = radio_cpp.index("{", start) + 1
    depth = 1
    while depth:
        depth += (radio_cpp[end] == "{") - (radio_cpp[end] == "}")
        end += 1
    return radio_cpp[start:end]


fem_start = radio_cpp.index("#if defined(WIFI_LORA_32_V4) && (defined(USE_KCT8103L_PA)")
fem_end = radio_cpp.index("Radio::Radio()")
fem_block = radio_cpp[fem_start:fem_end]

CODE = (
    r'''
#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <deque>
#include <string>
#include <utility>
#include <vector>
#define ESP_PLATFORM 1
#include "RadioCrc.h"
#include "RadioSettings.h"

namespace RadioSettings {
DutyCycleState g_persistentDutyCycleState;
}

using byte = uint8_t;
#define OUTPUT 1
#define LOW 0
#define HIGH 1
#define GPIO_NUM_2 2
#define GPIO_NUM_5 5
#define GPIO_NUM_7 7
#define GPIO_NUM_8 8
#define GPIO_NUM_12 12
#define GPIO_NUM_13 13
#define GPIO_NUM_14 14
#define GPIO_NUM_18 18
#define GPIO_NUM_19 19
#define GPIO_NUM_23 23
#define GPIO_NUM_26 26
#define GPIO_NUM_27 27
#define GPIO_NUM_33 33
#define GPIO_NUM_46 46
#if defined(BOARD_TTGO_LORA32)
#define RADIO_NSS GPIO_NUM_18
#define RADIO_RST GPIO_NUM_23
#define RADIO_IRQ GPIO_NUM_26
#define RADIO_GPIO GPIO_NUM_33
#define RADIO_SCK GPIO_NUM_5
#define RADIO_MISO GPIO_NUM_19
#define RADIO_MOSI GPIO_NUM_27
#else
#define RADIO_NSS GPIO_NUM_8
#define RADIO_RST GPIO_NUM_12
#define RADIO_IRQ GPIO_NUM_14
#define RADIO_GPIO GPIO_NUM_13
#endif
#define RADIOLIB_NC 0xFFFFFFFFUL
#define RADIOLIB_ERR_NONE 0
#define RADIOLIB_ERR_CHIP_NOT_FOUND -2
#define RADIOLIB_ERR_PACKET_TOO_LONG -4
#define RADIOLIB_ERR_TX_TIMEOUT -5
#define RADIOLIB_ERR_INVALID_OUTPUT_POWER -13
#define RADIOLIB_ERR_WRONG_MODEM -20
#define END_OF_MODE_TABLE { Module::MODE_END, { LOW } }
#define ESP_RST_POWERON 1
#define ESP_RST_SW 3

static int gResetReason = ESP_RST_SW;
int esp_reset_reason() { return gResetReason; }

static uint32_t gMs = 0;
static std::vector<std::string> gTrace;
static unsigned gRefusalLogs = 0;
uint32_t millis() { return gMs; }
void pinMode(uint8_t, uint8_t) {}
void digitalWrite(uint8_t pin, uint8_t val) {
    gTrace.push_back("dw:" + std::to_string(pin) + ":" + std::to_string(val));
}
void delay(uint32_t ms) { gTrace.push_back("d:" + std::to_string(ms)); gMs += ms; }
struct { bool begun = false; void begin(int, int, int, int) { begun = true; } } SPI;
void info(const char*, ...) {}
void error(const char* fmt, ...) {
    char b[224]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof(b), fmt, a); va_end(a);
    if (std::string(b).find("quota horaire") != std::string::npos) ++gRefusalLogs;
}

struct Module {
    static constexpr size_t RFSWITCH_MAX_PINS = 5;
    enum Mode { MODE_IDLE, MODE_RX, MODE_TX, MODE_END };
    struct RfSwitchMode_t { Mode mode; uint8_t values[5]; };
    Module(int, int, int, int) {}
};
struct ChipMock {
    bool rxArmed = false, switchTable = false, switchPins = false;
    int16_t beginResult = 0, freqResult = 0, powerResult = 0, standbyResult = 0, txResult = 0;
    int8_t powerDbm = 10; // RadioLib SX1262 default (+10 dBm)
    size_t txCalls = 0, standbyCalls = 0;
    void setRfSwitchTable(const uint32_t*, const Module::RfSwitchMode_t*) { switchTable = true; }
    void setRfSwitchPins(uint32_t, uint32_t) { switchPins = true; }
    int16_t beginFSK() { gTrace.push_back("beginFSK"); return beginResult; }
    int16_t setFrequency(float) { return freqResult; }
    int16_t setBitRate(float) { return 0; }
    int16_t setFrequencyDeviation(float) { return 0; }
    int16_t setOutputPower(int8_t dbm) {
        if (powerResult == 0) powerDbm = dbm;
        return powerResult;
    }
    int16_t setRxBandwidth(float) { return 0; }
    int16_t setPreambleLength(size_t) { return 0; }
    int16_t standby() { ++standbyCalls; if (standbyResult == 0) rxArmed = false; return standbyResult; }
#if defined(RADIO_SX1276)
    int16_t setCRC(bool, bool) { return 0; }
#else
    int16_t setCRC(uint8_t, uint16_t, uint16_t, bool) { return 0; }
#endif
    int16_t variablePacketLengthMode(uint8_t) { return 0; }
    int16_t transmit(byte*, size_t) { ++txCalls; return txResult; }
};
class Radio {
public:
    static constexpr uint8_t MAX_RX_PACKET_LENGTH = RadioCrc::MAX_PAYLOAD;
    static constexpr int16_t ERR_DUTY_CYCLE = -32001;
    static constexpr int16_t ERR_TX_NOT_CONFIGURED = -32002;
    ChipMock _radio;
    bool _txConfigured = false;
    uint32_t _lastActivityMs = 0;
    RadioSettings::DutyCycleTracker _dutyCycle;
    static uint32_t dutyClockMs() { return gMs; }
    int16_t preflightTransmit(size_t len, uint32_t reserveUs = 0) {
        if (len > MAX_RX_PACKET_LENGTH) return RADIOLIB_ERR_PACKET_TOO_LONG;
        if (!_txConfigured) return ERR_TX_NOT_CONFIGURED;
        const uint32_t nowMs = dutyClockMs();
        if (!_dutyCycle.canTransmit(len, nowMs, reserveUs)) {
            if (_dutyCycle.shouldLogRefusal(nowMs)) {
                error("[RADIO] Émission refusée : quota horaire 0,1 %% atteint (%lu / %lu ms).",
                      static_cast<unsigned long>((_dutyCycle.rollingAirtimeUs(nowMs) + 500UL) / 1000UL),
                      static_cast<unsigned long>((RadioSettings::MAX_HOURLY_AIRTIME_US - reserveUs) / 1000UL));
            }
            return ERR_DUTY_CYCLE;
        }
        return RADIOLIB_ERR_NONE;
    }
    void init(float rxBandwidth = RadioSettings::DEFAULT_RX_BANDWIDTH,
              bool lnaBypass = RadioSettings::DEFAULT_LNA_BYPASS);
    int16_t transmit(byte data[], size_t len);
};
'''
    + fem_block
    + "\n"
    + extract_fn("int16_t Radio::transmit(")
    + "\n"
    + extract_fn("void Radio::init(")
    + r'''
static size_t pos(const std::string& item, size_t from = 0) {
    for (size_t i = from; i < gTrace.size(); ++i) if (gTrace[i] == item) return i;
    assert(false); return 0;
}

static void checkRestartBoundary(bool refusalBeforeRestart, bool lateRestart) {
    using namespace RadioSettings;
    DutyCycleTracker d;
    d.restore(true, 0, false);
    auto send = [&](unsigned bytes, unsigned t) {
        assert(d.canTransmit(bytes, t));
        const unsigned end = t + (airtimeUs(bytes) + 999U) / 1000U;
        d.record(bytes, end);
    };
    send(10, 100); // Sets first bucket boundary; expires before restart.
    for (unsigned t = 1000; t <= 3600000; t += 1000) {
        if (t >= 59000 && t <= 3139000 && (t - 59000) % 20000 == 0)
            send(63, t + 900); // 155 packets starting at 59.9 s
        if (t == 3400000) send(55, t);
    }
    if (refusalBeforeRestart) {
        assert(!d.canTransmit(63, 3629000));
        d.shouldLogRefusal(3629000);
    }
    if (lateRestart) (void)d.rollingAirtimeUs(3630000);
    d.restore(false, 2000, true);
    const uint32_t inHour = 155UL * airtimeUs(63) + airtimeUs(55);
    assert(inHour + airtimeUs(63) > MAX_HOURLY_AIRTIME_US);
    assert(!d.canTransmit(63, 2000));
    assert(d.rollingAirtimeUs(2000) >= inHour);
}

static void checkSaturationWithFrequentRestarts() {
    using namespace RadioSettings;
    DutyCycleTracker d;
    d.restore(true, 0, false);
    uint64_t wallMs = 0;
    uint32_t localMs = 0;
    std::deque<std::pair<uint64_t, uint32_t>> window;
    uint64_t windowSumUs = 0;
    // 3 hours of continuous saturation attempts with a software restart every 20 minutes.
    for (uint32_t step = 0; step <= 180U * 60U; ++step) {
        if (step > 0 && step % (20U * 60U) == 0) {
            wallMs += 1500ULL; // real 1.5 s reboot gap
            localMs = 400U;
            d.restore(false, localMs, true);
        }
        while (!window.empty() && wallMs >= window.front().first + 3600000ULL) {
            windowSumUs -= window.front().second;
            window.pop_front();
        }
        if (d.canTransmit(63, localMs)) {
            const uint32_t us = airtimeUs(63);
            d.record(63, localMs);
            window.emplace_back(wallMs, us);
            windowSumUs += us;
            assert(windowSumUs <= MAX_HOURLY_AIRTIME_US);
        }
        wallMs += 1000ULL;
        localMs += 1000U;
    }
    assert(windowSumUs > 3000000ULL && windowSumUs <= MAX_HOURLY_AIRTIME_US);
}

int main(int argc, char** argv) {
    byte f63[63] = {}, f10[10] = {};

    // Subprocess modes test fresh s_bootInitialized == false on cold power-on vs software restart.
    if (argc == 2 && strcmp(argv[1], "poweron") == 0) {
        RadioSettings::DutyCycleTracker preBoot;
        preBoot.record(63, 100);
        assert(preBoot.rollingAirtimeUs(100) == 23040UL);
        gResetReason = ESP_RST_POWERON;
        Radio bootRadio;
        bootRadio.init(); // 1st init() under POWERON clears valid RTC RAM once
        assert(bootRadio._dutyCycle.rollingAirtimeUs(gMs) == 0);
        assert(bootRadio.transmit(f63, 63) == 0 && bootRadio._dutyCycle.rollingAirtimeUs(gMs) == 23040UL);
        bootRadio.init(); // 2nd init() in same boot (POWERON still reported) preserves quota
        assert(bootRadio._dutyCycle.rollingAirtimeUs(gMs) == 23040UL);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "sw_restart") == 0) {
        // Seed saturated airtime after 27+ days of uptime (0x90000000UL) before ESP.restart().
        RadioSettings::DutyCycleTracker preRestart;
        const uint32_t highUptime = 0x90000000UL;
        for (int i = 0; i < 156; ++i) preRestart.record(63, highUptime + i * 10U);
        assert(preRestart.rollingAirtimeUs(highUptime + 2000U) == 156UL * 23040UL);
        gResetReason = ESP_RST_SW;
        gMs = 2000U;
        Radio restarted;
        restarted.init(); // 1st init() under ESP_RST_SW re-anchors without losing quota
        assert(restarted._dutyCycle.rollingAirtimeUs(gMs) == 156UL * 23040UL);
        assert(restarted.transmit(f10, 10) == Radio::ERR_DUTY_CYCLE);
        return 0;
    }

    static_assert(RadioSettings::airtimeUs(10) == 6080UL, "10 B");
    static_assert(RadioSettings::airtimeUs(23) == 10240UL, "23 B");
    static_assert(RadioSettings::airtimeUs(63) == 23040UL, "63 B");
    static_assert(RadioSettings::DUTY_CYCLE_BUCKETS == 61, "61 1-min buckets for continuous 1-hour window");

    // 1. Uninitialized radio or failed setOutputPower / setFrequency blocks TX completely.
    RadioSettings::DutyCycleTracker::resetForColdBoot();
    {
        Radio uninit;
        assert(uninit.transmit(f10, 10) == Radio::ERR_TX_NOT_CONFIGURED && uninit._radio.txCalls == 0);

        uninit._radio.powerResult = RADIOLIB_ERR_INVALID_OUTPUT_POWER;
        uninit.init();
        assert(!uninit._txConfigured && uninit._radio.powerDbm == 10);
        assert(uninit.transmit(f10, 10) == Radio::ERR_TX_NOT_CONFIGURED && uninit._radio.txCalls == 0);

        uninit._radio.powerResult = 0;
        uninit._radio.freqResult = -12;
        uninit.init();
        assert(!uninit._txConfigured && uninit.transmit(f10, 10) == Radio::ERR_TX_NOT_CONFIGURED);
    }

    // 2. Power configuration (0 dBm with external PA, +10 dBm without) and no duplicate RADIO_RST pulse.
    gTrace.clear();
    gMs = 0xFFFF8AD0UL; // exercise 32-bit millis() wraparound
    Radio r;
    r.init();
    assert(r._txConfigured);
    for (const auto& ev : gTrace) {
        assert(ev != ("dw:" + std::to_string(RADIO_RST) + ":0"));
    }
    const size_t beginIdx = pos("beginFSK");
#if defined(WIFI_LORA_32_V4) && (defined(USE_KCT8103L_PA) || defined(USE_GC1109_PA))
    assert(RadioSettings::hasExternalPa() && r._radio.powerDbm == 0 && r._radio.switchTable);
    assert(pos("dw:7:1", pos("dw:7:0")) < beginIdx);
#else
    assert(!RadioSettings::hasExternalPa() && r._radio.powerDbm == 10);
    (void)beginIdx;
#endif
#if defined(BOARD_TTGO_LORA32)
    assert(SPI.begun);
#endif

    // 3. Conservative airtime accounting: pre-TX standby failure charges 0; post-start TX_TIMEOUT charges frame.
    r._radio.standbyResult = -1;
    assert(r.transmit(f63, 63) == -1 && r._dutyCycle.rollingAirtimeUs(gMs) == 0);
    r._radio.standbyResult = 0;
    r._radio.txResult = RADIOLIB_ERR_TX_TIMEOUT;
    assert(r.transmit(f63, 63) == RADIOLIB_ERR_TX_TIMEOUT && r._dutyCycle.rollingAirtimeUs(gMs) == 23040UL);
    r._radio.txResult = RADIOLIB_ERR_NONE;

    // 4. Continuous 1-hour enforcement across 61 buckets (no premature expiry at 59 min 00.001 s).
    RadioSettings::DutyCycleTracker::resetForColdBoot();
    gRefusalLogs = 0;
    const uint32_t t0 = gMs;
    assert(r._dutyCycle.rollingAirtimeUs(t0) == 0);
    gMs += 59999UL; // Very end of bucket 0
    for (int i = 0; i < 156; ++i) assert(r.transmit(f63, 63) == 0);
    assert(r._dutyCycle.rollingAirtimeUs(gMs) == 156UL * 23040UL); // 3,594,240 us

    // 157th frame refused before standby(), keeping RX armed; log throttled to 1/min.
    r._radio.rxArmed = true;
    const size_t sb = r._radio.standbyCalls, tx = r._radio.txCalls;
    assert(r.transmit(f63, 63) == Radio::ERR_DUTY_CYCLE);
    assert(r.transmit(f10, 10) == Radio::ERR_DUTY_CYCLE);
    assert(r._radio.rxArmed && r._radio.standbyCalls == sb && r._radio.txCalls == tx && gRefusalLogs == 1);

    gMs += (60UL * 60000UL - 59999UL);
    assert(r._dutyCycle.rollingAirtimeUs(gMs) == 156UL * 23040UL);
    assert(r.transmit(f10, 10) == Radio::ERR_DUTY_CYCLE && gRefusalLogs == 2);
    gMs += 59900UL; // 3,599,901 ms after t0 + 59,999 ms
    assert(r._dutyCycle.rollingAirtimeUs(gMs) == 156UL * 23040UL);
    assert(r.transmit(f10, 10) == Radio::ERR_DUTY_CYCLE);

    // 5. Persistence across Radio::init() re-configuration AND simulated software restart (millis() reset to 0).
    r.init();
    assert(r._dutyCycle.rollingAirtimeUs(gMs) == 156UL * 23040UL);
    assert(r.transmit(f10, 10) == Radio::ERR_DUTY_CYCLE);

    gMs = 0;
    r._dutyCycle.restore(false, gMs, true);
    assert(r._dutyCycle.rollingAirtimeUs(gMs) == 156UL * 23040UL);
    assert(r.transmit(f10, 10) == Radio::ERR_DUTY_CYCLE);

    // 100 ms later (completing the 61st minute), bucket 0 expires!
    gMs += 100UL;
    assert(r._dutyCycle.rollingAirtimeUs(gMs) == 0);
    assert(r.transmit(f63, 63) == 0);

    // 6. Restart boundary regressions (refused TX before restart, late restart, and 20-min restarts under saturation).
    checkRestartBoundary(false, false);
    checkRestartBoundary(true, false);
    checkRestartBoundary(false, true);
    checkSaturationWithFrequentRestarts();

    // Corrupting persistent state checksum self-heals cleanly without UB or bogus quota lockup.
    RadioSettings::persistentDutyCycleState().checksum ^= 0xDEADBEEFUL;
    assert(r._dutyCycle.rollingAirtimeUs(gMs) == 0);
    return 0;
}
'''
)

VARIANTS = [
    ("v3", ["-DWIFI_LoRa_32_V3"]),
    ("v4_stock_none_pa", ["-DWIFI_LORA_32_V4", "-DUSE_NONE_PA"]),
    ("v4_3_kct8103l", ["-DWIFI_LORA_32_V4", "-DUSE_KCT8103L_PA"]),
    ("v4_custom_gc1109", ["-DWIFI_LORA_32_V4", "-DUSE_GC1109_PA"]),
    ("ttgo", ["-DBOARD_TTGO_LORA32", "-DRADIO_SX1276"]),
]

with tempfile.TemporaryDirectory(prefix="frisquet-radio-compliance-") as d:
    cpp = Path(d) / "test.cpp"
    cpp.write_text(CODE, encoding="utf-8")
    for name, defines in VARIANTS:
        out = Path(d) / f"t_{name}"
        subprocess.run(
            ["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
             *defines, "-I", str(ROOT / "src"), str(cpp), "-o", str(out)],
            check=True,
        )
        subprocess.run([str(out), "poweron"], check=True)
        subprocess.run([str(out), "sw_restart"], check=True)
        subprocess.run([str(out)], check=True)

print("OK: 868.96 MHz TX power (0/+10 dBm), TX config gate, FEM sequence, and persistent 61-bucket 0.1% duty-cycle verified")
