#pragma once
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <deque>
#include <functional>
#include <vector>
using byte = uint8_t;
using std::isnan;
#include "radio-types.inc"
constexpr int16_t RADIOLIB_ERR_NONE = 0, RADIOLIB_ERR_RX_TIMEOUT = -6,
                  RADIOLIB_ERR_TX_TIMEOUT = -5,
                  RADIOLIB_ERR_ADDRESS_NOT_FOUND = -9;
constexpr size_t RADIOLIB_SX126X_MAX_PACKET_LENGTH = 255;
uint32_t clockMs = 0;
uint32_t millis() {
    return clockMs;
}
void delay(uint32_t);
void info(const char *, ...) {
}
std::function<void(bool)> onLogRadio;
void logRadio(bool rx, const byte *, size_t, float = 0) {
    if (onLogRadio) onLogRadio(rx);
}
struct NetworkID {
    byte bytes[4];
};
struct Radio {
    struct Packet {
        std::vector<byte> data;
        int16_t result = 0;
    };
    std::deque<Packet> packets;
    uint32_t lastActivityMs() const { return 0; }
    uint32_t _mockRecordedTx = 0;
    bool postTxFailure = false;
    template <typename Self = Radio>
    static auto dutyRecorded(const Self &s, int) -> decltype(s._dutyCycle.recordedCount()) {
        return s._dutyCycle.recordedCount();
    }
    template <typename Self = Radio>
    static uint32_t dutyRecorded(const Self &, long) { return 0; }
    uint32_t recordedTransmissions() const { return _mockRecordedTx + dutyRecorded(*this, 0); }
    size_t lastLength = 0;
    unsigned reads = 0, rearms = 0, syncChanges = 0;
    std::vector<std::vector<byte>> sent;
    int16_t txResult = 0;
    int16_t rearmResult = 0;
    bool armed = true;
    bool hasReceivedPacket() { return !packets.empty(); }
    int16_t readData(byte *out, size_t) {
        ++reads;
        armed = false;
        if (packets.empty())
            return RADIOLIB_ERR_RX_TIMEOUT;
        auto packet = packets.front();
        packets.pop_front();
        lastLength = packet.data.size();
        memcpy(out, packet.data.data(), lastLength);
        return packet.result;
    }
    int16_t startReceive() {
        ++rearms;
        armed = rearmResult == 0;
        return rearmResult;
    }
    static constexpr size_t CAPTURE_LENGTH = 80;
    unsigned captures = 0;
    bool capturing = false;
    int16_t startCapture() {
        ++captures;
        capturing = rearmResult == 0;
        return rearmResult;
    }
    int16_t readCapture(byte *out, size_t &length, float &rssi) {
        assert(capturing);
        capturing = false;
        const int16_t result = readData(out, 0);
        length = lastLength;
        rssi = -60;
        return result;
    }
    size_t getPacketLength() { return lastLength; }
    float getLastPacketRSSI() { return -55; }
    void setSyncWord(byte *, size_t) { ++syncChanges; }
    int16_t preflightTransmit(size_t, uint32_t = 0) { return 0; }
    int16_t transmit(byte *data, size_t n) {
        sent.emplace_back(data, data + n);
        armed = false;
        if (txResult == 0 || txResult == RADIOLIB_ERR_TX_TIMEOUT || postTxFailure) {
            ++_mockRecordedTx;
            postTxFailure = false;
        }
        return txResult;
    }
    int16_t receive(byte *, size_t) {
        assert(false && "un appel occupé ne doit pas lancer de réception");
        return -1;
    }
};
#include "radio-declarations.inc"
volatile bool FrisquetRadio::receivedFlag = false, FrisquetRadio::interruptReceive = false;
#include "radio-methods.inc"
