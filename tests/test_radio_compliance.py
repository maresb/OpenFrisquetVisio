"""Verify 868.96 MHz TX power (0/+10 dBm), TX-config gate, and FEM reset sequence."""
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
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>
#include "RadioCrc.h"
#include "RadioSettings.h"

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
#define RADIOLIB_ERR_INVALID_OUTPUT_POWER -13
#define END_OF_MODE_TABLE { Module::MODE_END, { LOW } }

static uint32_t gMs = 0;
static std::vector<std::string> gTrace;
uint32_t millis() { return gMs; }
void pinMode(uint8_t, uint8_t) {}
void digitalWrite(uint8_t pin, uint8_t val) {
    gTrace.push_back("dw:" + std::to_string(pin) + ":" + std::to_string(val));
}
void delay(uint32_t ms) { gTrace.push_back("d:" + std::to_string(ms)); gMs += ms; }
struct { bool begun = false; void begin(int, int, int, int) { begun = true; } } SPI;
void info(const char*, ...) {}
void error(const char*, ...) {}

struct Module {
    static constexpr size_t RFSWITCH_MAX_PINS = 5;
    enum Mode { MODE_IDLE, MODE_RX, MODE_TX, MODE_END };
    struct RfSwitchMode_t { Mode mode; uint8_t values[5]; };
    Module(int, int, int, int) {}
};
struct ChipMock {
    bool switchTable = false, switchPins = false;
    int16_t beginResult = 0, freqResult = 0, powerResult = 0;
    int8_t powerDbm = 10;
    size_t txCalls = 0;
    void setRfSwitchTable(const uint32_t*, const Module::RfSwitchMode_t*) { switchTable = true; }
    void setRfSwitchPins(uint32_t, uint32_t) { switchPins = true; }
    int16_t beginFSK() { gTrace.push_back("beginFSK"); return beginResult; }
    int16_t setFrequency(float) { return freqResult; }
    int16_t setBitRate(float) { return 0; }
    int16_t setFrequencyDeviation(float) { return 0; }
    int16_t setOutputPower(int8_t dbm) { if (powerResult == 0) powerDbm = dbm; return powerResult; }
    int16_t setRxBandwidth(float) { return 0; }
    int16_t setPreambleLength(size_t) { return 0; }
    int16_t standby() { return 0; }
#if defined(RADIO_SX1276)
    int16_t setCRC(bool, bool) { return 0; }
#else
    int16_t setCRC(uint8_t, uint16_t, uint16_t, bool) { return 0; }
#endif
    int16_t variablePacketLengthMode(uint8_t) { return 0; }
    int16_t transmit(byte*, size_t) { ++txCalls; return 0; }
};
class Radio {
public:
    static constexpr uint8_t MAX_RX_PACKET_LENGTH = RadioCrc::MAX_PAYLOAD;
    static constexpr int16_t ERR_TX_NOT_CONFIGURED = -32002;
    ChipMock _radio;
    bool _txConfigured = false;
    uint32_t _lastActivityMs = 0;
    int16_t preflightTransmit(size_t len) const {
        if (len > MAX_RX_PACKET_LENGTH) return RADIOLIB_ERR_PACKET_TOO_LONG;
        return _txConfigured ? RADIOLIB_ERR_NONE : ERR_TX_NOT_CONFIGURED;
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

int main() {
    byte f10[10] = {}, f64[64] = {};
    Radio uninit;
    assert(uninit.transmit(f10, 10) == Radio::ERR_TX_NOT_CONFIGURED && uninit._radio.txCalls == 0);
    assert(uninit.transmit(f64, 64) == RADIOLIB_ERR_PACKET_TOO_LONG);
    uninit._radio.powerResult = RADIOLIB_ERR_INVALID_OUTPUT_POWER;
    uninit.init();
    assert(!uninit._txConfigured && uninit.transmit(f10, 10) == Radio::ERR_TX_NOT_CONFIGURED);
    uninit._radio.powerResult = 0;
    uninit._radio.freqResult = -12;
    uninit.init();
    assert(!uninit._txConfigured && uninit.transmit(f10, 10) == Radio::ERR_TX_NOT_CONFIGURED);

    gTrace.clear();
    Radio r;
    r.init();
    assert(r._txConfigured && r.transmit(f10, 10) == 0 && r._radio.txCalls == 1);
    for (const auto& ev : gTrace) assert(ev != ("dw:" + std::to_string(RADIO_RST) + ":0"));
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

with tempfile.TemporaryDirectory(prefix="frisquet-radio-tx-power-") as d:
    cpp = Path(d) / "test.cpp"
    cpp.write_text(CODE, encoding="utf-8")
    for name, defines in VARIANTS:
        out = Path(d) / f"t_{name}"
        subprocess.run(
            ["c++", "-std=c++11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
             *defines, "-I", str(ROOT / "src"), str(cpp), "-o", str(out)],
            check=True,
        )
        subprocess.run([str(out)], check=True)

print("OK: 868.96 MHz TX power (0/+10 dBm), TX config gate, and FEM sequence verified")
