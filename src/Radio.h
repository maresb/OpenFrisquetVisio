#pragma once

#include <Board.h>
#include <RadioLib.h>
#include <math.h>
#include "RadioSettings.h"
#include "RadioCrc.h"

class Radio {

    public:
        static constexpr uint8_t MAX_RX_PACKET_LENGTH = RadioCrc::MAX_PAYLOAD;
        static constexpr int16_t ERR_TX_NOT_CONFIGURED = -32002;
        Radio();
        void init(float rxBandwidth = RadioSettings::DEFAULT_RX_BANDWIDTH,
                  bool lnaBypass = RadioSettings::DEFAULT_LNA_BYPASS);

        int16_t preflightTransmit(size_t len) const {
            if (len > MAX_RX_PACKET_LENGTH) return RADIOLIB_ERR_PACKET_TOO_LONG;
            return _txConfigured ? RADIOLIB_ERR_NONE : ERR_TX_NOT_CONFIGURED;
        }

        int16_t startReceive() { return _radio.startReceive(); }
        int16_t receive(uint8_t data[], size_t len);
        int16_t readData(uint8_t data[], size_t len);
        bool hasReceivedPacket();
        float getLastPacketRSSI() const { return _lastPacketRSSI; }
        bool hasValidReception() const { return _hasValidReception; }
        uint32_t lastValidReceptionMs() const { return _lastValidReceptionMs; }
        uint32_t lastActivityMs() const { return _lastActivityMs; }
        int16_t transmit(byte data[], size_t len);
        // Capture brute synchronisée sur le préambule, NetworkID compris : sans
        // connaître le réseau. setNetworkID() puis startReceive() rétablissent l'écoute.
        static constexpr size_t CAPTURE_LENGTH = 80;
        int16_t startCapture() { return _radio.startCapture(); }
        int16_t readCapture(uint8_t* capture, size_t& length, float& rssi) { return _radio.readCapture(capture, length, rssi); }
        size_t getPacketLength() const { return _radio.lastRxLength; }
        void onReceive(void (*func)()) { _radio.setPacketReceivedAction(func);}
        void setSyncWord(uint8_t* syncWord, size_t len) { _radio.setSyncWord(syncWord, len); }

    private:
        int16_t finishReceive(int16_t result, const char* operation, const uint8_t* data, size_t requestedLength);
        // Les chemins bloquant et asynchrone partagent la lecture et le CRC
        // propres à la puce ; les métadonnées survivent à l'effacement IRQ.
#if defined(RADIO_SX1276)
        using RadioChip = SX1276;
#else
        using RadioChip = SX1262;
#endif
        struct PacketRadio : public RadioChip {
            using RadioChip::RadioChip;
            uint16_t lastRxIrq = 0;
            size_t lastRxLength = 0;
            uint8_t lastRxOffset = 0;
            uint8_t raw[RadioCrc::RAW_LENGTH] = {};
            size_t rawLength = 0;
            RadioCrc::Result crcResult;
            int16_t startCapture();
            int16_t readCapture(uint8_t* capture, size_t& length, float& rssi);
            int16_t startReceive() override;
            int16_t receive(uint8_t* data, size_t len, RadioLibTime_t timeout = 0) override;
            int16_t readData(uint8_t* data, size_t len) override;
#if !defined(RADIO_SX1276)
            int16_t startReceiveWithLimit(uint32_t timeout);
#endif
        };
        PacketRadio _radio;
        float _lastPacketRSSI = NAN;
        bool _hasValidReception = false;
        bool _txConfigured = false;
        uint32_t _lastValidReceptionMs = 0;
        uint32_t _lastActivityMs = 0;
};
