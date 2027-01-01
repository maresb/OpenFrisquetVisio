#include "Radio.h"
#include "Logs.h"
#if defined(ESP_PLATFORM)
#include <esp_attr.h>
#include <esp_system.h>
namespace RadioSettings {
RTC_NOINIT_ATTR DutyCycleState g_persistentDutyCycleState;
}
#endif

#if defined(RADIO_SX1276)
int16_t Radio::PacketRadio::startReceive() {
    int16_t result = standby();
    if(result != RADIOLIB_ERR_NONE) return result;
    if(getActiveModem() != RADIOLIB_SX127X_FSK_OOK) return RADIOLIB_ERR_WRONG_MODEM;
    result = setCRC(true, false); // CCITT, init 0x1D0F, résultat inversé.
    if(result != RADIOLIB_ERR_NONE) return result;
    // Conserver les paquets CRC invalides pour les compter et les journaliser.
    result = getMod()->SPIsetRegValue(RADIOLIB_SX127X_REG_PACKET_CONFIG_1,
                                     RADIOLIB_SX127X_CRC_AUTOCLEAR_OFF, 3, 3);
    if(result != RADIOLIB_ERR_NONE) return result;
    result = variablePacketLengthMode(MAX_RX_PACKET_LENGTH);
    if(result != RADIOLIB_ERR_NONE) return result;
    return SX1276::startReceive(0, RADIOLIB_IRQ_RX_DEFAULT_FLAGS, RADIOLIB_IRQ_RX_DEFAULT_MASK, 0);
}

int16_t Radio::PacketRadio::receive(uint8_t* data, size_t len, RadioLibTime_t timeout) {
    // Même budget que le SX1262 : environ 408 ms si la longueur est inconnue.
    const uint32_t timeoutMs = timeout ? timeout : static_cast<uint32_t>((len ? len : 255) * 8.0f / 25.0f * 5.0f);
    int16_t result = startReceive();
    if(result != RADIOLIB_ERR_NONE) return result;
    const uint32_t started = getMod()->hal->millis();
    while(!getMod()->hal->digitalRead(getMod()->getIrq())) {
        getMod()->hal->yield();
        if(getMod()->hal->millis() - started > timeoutMs) {
            standby();
            clearIrqFlags(RADIOLIB_SX127X_FLAGS_ALL);
            return RADIOLIB_ERR_RX_TIMEOUT;
        }
    }
    return readData(data, len);
}

int16_t Radio::PacketRadio::readData(uint8_t* data, size_t len) {
    lastRxLength = 0;
    lastRxOffset = 0;
    rawLength = 0;
    crcResult = RadioCrc::Result();
    int16_t result = standby();
    if(result != RADIOLIB_ERR_NONE) return result;
    lastRxIrq = getIrqFlags();
    if(lastRxIrq & (RADIOLIB_SX127X_FLAG_FIFO_OVERRUN << 8)) {
        clearIrqFlags(RADIOLIB_SX127X_FLAGS_ALL);
        return RADIOLIB_ERR_CRC_MISMATCH;
    }
    if(!(lastRxIrq & (RADIOLIB_SX127X_FLAG_PAYLOAD_READY << 8))) return RADIOLIB_ERR_RX_TIMEOUT;
    // Dépiler la longueur une seule fois : getPacketLength() pourrait consommer
    // un octet de la trame suivante. Le CRC matériel n'est pas placé en FIFO.
    const uint8_t length = getMod()->SPIreadRegister(RADIOLIB_SX127X_REG_FIFO);
    if(length == 0 || length > MAX_RX_PACKET_LENGTH) {
        clearIrqFlags(RADIOLIB_SX127X_FLAGS_ALL);
        return RADIOLIB_ERR_CRC_MISMATCH;
    }
    raw[0] = length;
    getMod()->SPIreadRegisterBurst(RADIOLIB_SX127X_REG_FIFO, length, raw + 1);
    rawLength = length + 1;
    lastRxLength = length;
    const size_t copied = len && len < length ? len : length;
    memcpy(data, raw + 1, copied);
    const bool crcOk = (lastRxIrq & (RADIOLIB_SX127X_FLAG_CRC_OK << 8)) != 0;
    clearIrqFlags(RADIOLIB_SX127X_FLAGS_ALL);
    return crcOk ? RADIOLIB_ERR_NONE : RADIOLIB_ERR_CRC_MISMATCH;
}
#else
int16_t Radio::PacketRadio::startReceive() {
    return startReceiveWithLimit(RADIOLIB_SX126X_RX_TIMEOUT_INF);
}

int16_t Radio::PacketRadio::startReceiveWithLimit(uint32_t timeout) {
    // RadioLib 7 conserve la longueur GFSK fixe lors de l'armement RX.
    int16_t result = standby();
    if (result != RADIOLIB_ERR_NONE) return result;
    if (getPacketType() != RADIOLIB_SX126X_PACKET_TYPE_GFSK) return RADIOLIB_ERR_WRONG_MODEM;
    // Désactiver le traitement matériel pour conserver longueur et CRC reçus.
    // Réappliquer explicitement la longueur brute avant chaque réception.
    result = setCRC(0);
    if (result != RADIOLIB_ERR_NONE) return result;
    result = fixedPacketLengthMode(RadioCrc::RAW_LENGTH);
    if (result != RADIOLIB_ERR_NONE) return result;
    return SX1262::startReceive(timeout, RADIOLIB_IRQ_RX_DEFAULT_FLAGS,
                               RADIOLIB_IRQ_RX_DEFAULT_MASK, RadioCrc::RAW_LENGTH);
}

int16_t Radio::PacketRadio::receive(uint8_t* data, size_t len, RadioLibTime_t timeout) {
    // Conserver les délais de RadioLib à 25 kbit/s (408 ms pour len == 0),
    // La capture brute dure toujours 68 octets, même pour une réponse courte.
    const size_t expectedLength = len == 0 ? RADIOLIB_SX126X_MAX_PACKET_LENGTH : RadioCrc::RAW_LENGTH;
    const uint32_t timeoutMs = timeout != 0 ? timeout
        : static_cast<uint32_t>(expectedLength * 8.0f / 25.0f * 5.0f);
    const uint32_t radioTimeout = static_cast<uint32_t>(timeoutMs * 1000.0f / 15.625f);
    int16_t result = startReceiveWithLimit(radioTimeout);
    if (result != RADIOLIB_ERR_NONE) return result;
    const uint32_t started = getMod()->hal->millis();
    bool softTimeout = false;
    while (!getMod()->hal->digitalRead(getMod()->getIrq())) {
        getMod()->hal->yield();
        if (getMod()->hal->millis() - started > timeoutMs) {
            softTimeout = true;
            break;
        }
    }
    result = standby();
    if (result != RADIOLIB_ERR_NONE && result != RADIOLIB_ERR_SPI_CMD_TIMEOUT) return result;
    if (softTimeout || (getIrqFlags() & RADIOLIB_SX126X_IRQ_TIMEOUT)) {
        clearIrqStatus();
        return RADIOLIB_ERR_RX_TIMEOUT;
    }
    return readData(data, len);
}

int16_t Radio::PacketRadio::readData(uint8_t* data, size_t len) {
    // Stabiliser le paquet et ses métadonnées pendant la copie. Le réarmement
    // reste à la charge de l'appelant, comme pour receive() bloquant.
    lastRxLength = 0;
    lastRxOffset = 0;
    rawLength = 0;
    crcResult = RadioCrc::Result();
    int16_t result = standby();
    if (result != RADIOLIB_ERR_NONE) return result;
    lastRxIrq = getIrqFlags();
    if (!(lastRxIrq & (RADIOLIB_SX126X_IRQ_RX_DONE | RADIOLIB_SX126X_IRQ_CRC_ERR
                       | RADIOLIB_SX126X_IRQ_HEADER_ERR))) {
        return RADIOLIB_ERR_RX_TIMEOUT;
    }

    // En RX continu, les paquets successifs peuvent avoir des offsets différents.
    // Lire la capture brute depuis l'offset réellement signalé par le SX1262.
    uint8_t status[2] = {0, 0};
    result = getMod()->SPIreadStream(RADIOLIB_SX126X_CMD_GET_RX_BUFFER_STATUS, status, 2);
    if (result != RADIOLIB_ERR_NONE) return result;
    lastRxOffset = status[1];
    rawLength = status[0] < sizeof(raw) ? status[0] : sizeof(raw);
    result = readBuffer(raw, static_cast<uint8_t>(rawLength), lastRxOffset);
    if (result != RADIOLIB_ERR_NONE) return result;
    result = clearIrqStatus();
    if (result != RADIOLIB_ERR_NONE) return result;
    // Décoder dans un tampon local : ne pas dépasser len lors de la copie.
    uint8_t payload[MAX_RX_PACKET_LENGTH];
    if (status[0] == sizeof(raw) && (lastRxIrq & RADIOLIB_SX126X_IRQ_RX_DONE)
        && !(lastRxIrq & (RADIOLIB_SX126X_IRQ_CRC_ERR | RADIOLIB_SX126X_IRQ_HEADER_ERR))) {
        crcResult = RadioCrc::decode(raw, rawLength, payload);
    }
    lastRxLength = crcResult.length;
    const bool accepted = crcResult.status == RadioCrc::Status::Valid
        || crcResult.status == RadioCrc::Status::Repaired;
    const size_t capturedLength = len != 0 && len < lastRxLength ? len : lastRxLength;
    if (capturedLength) memcpy(data, accepted ? payload : raw + 1, capturedLength);
    return accepted ? RADIOLIB_ERR_NONE : RADIOLIB_ERR_CRC_MISMATCH;
}

#endif

#if defined(RADIO_SX1276)
int16_t Radio::PacketRadio::startCapture() { return RADIOLIB_ERR_UNSUPPORTED; }
int16_t Radio::PacketRadio::readCapture(uint8_t*, size_t&, float&) { return RADIOLIB_ERR_UNSUPPORTED; }
#else
int16_t Radio::PacketRadio::startCapture() {
    int16_t result = standby();
    if (result != RADIOLIB_ERR_NONE) return result;
    // Un seul octet : RadioLib choisit alors un détecteur de 8 bits, adapté aux préambules courts.
    uint8_t preamble[] = {0xAA};
    result = setSyncWord(preamble, sizeof(preamble));
    if (result != RADIOLIB_ERR_NONE) return result;
    result = setCRC(0);
    if (result != RADIOLIB_ERR_NONE) return result;
    result = fixedPacketLengthMode(CAPTURE_LENGTH);
    if (result != RADIOLIB_ERR_NONE) return result;
    return SX1262::startReceive(RADIOLIB_SX126X_RX_TIMEOUT_INF, RADIOLIB_IRQ_RX_DEFAULT_FLAGS,
                               RADIOLIB_IRQ_RX_DEFAULT_MASK, CAPTURE_LENGTH);
}

int16_t Radio::PacketRadio::readCapture(uint8_t* capture, size_t& length, float& rssi) {
    length = 0;
    int16_t result = standby();
    if (result != RADIOLIB_ERR_NONE) return result;
    uint8_t status[2] = {0, 0};
    result = getMod()->SPIreadStream(RADIOLIB_SX126X_CMD_GET_RX_BUFFER_STATUS, status, 2);
    if (result != RADIOLIB_ERR_NONE) return result;
    const size_t received = status[0] < CAPTURE_LENGTH ? status[0] : CAPTURE_LENGTH;
    result = readBuffer(capture, static_cast<uint8_t>(received), status[1]);
    if (result != RADIOLIB_ERR_NONE) return result;
    // Niveau relevé à la synchronisation : la moyenne inclurait le bruit capté après la trame.
    rssi = ((getPacketStatus() >> 8) & 0xFF) / -2.0f;
    length = received;
    return clearIrqStatus();
}
#endif

int16_t Radio::transmit(byte data[], size_t len) {
    const int16_t preflight = preflightTransmit(len);
    if (preflight != RADIOLIB_ERR_NONE) return preflight;
    // Restaurer le format sur l'air : longueur variable et CRC matériel.
    int16_t result = _radio.standby();
    if (result != RADIOLIB_ERR_NONE) return result;
#if defined(RADIO_SX1276)
    result = _radio.setCRC(true, false);
#else
    result = _radio.setCRC(2, 0x1D0F, 0x1021, true);
#endif
    if (result != RADIOLIB_ERR_NONE) return result;
    result = _radio.variablePacketLengthMode(MAX_RX_PACKET_LENGTH);
    if (result != RADIOLIB_ERR_NONE) return result;
    result = _radio.transmit(data, len);
    // Comptabiliser toute tentative susceptible d'avoir activé l'émetteur
    // (RadioLib peut retourner RADIOLIB_ERR_TX_TIMEOUT après le départ TX).
    if (result != RADIOLIB_ERR_PACKET_TOO_LONG && result != RADIOLIB_ERR_WRONG_MODEM) {
        const uint32_t nowMs = dutyClockMs();
        _lastActivityMs = nowMs;
        _dutyCycle.record(len, nowMs);
    }
    return result;
}

int16_t Radio::receive(uint8_t data[], size_t len) {
    _radio.lastRxIrq = 0;
    _radio.lastRxLength = 0;
    _radio.lastRxOffset = 0;
    return finishReceive(_radio.receive(data, len), "receive", data, len);
}

int16_t Radio::readData(uint8_t data[], size_t len) {
    _radio.lastRxIrq = 0;
    _radio.lastRxLength = 0;
    _radio.lastRxOffset = 0;
    // Le contenu du tampon survit à sa lecture, contrairement aux IRQ. Sans
    // nouvel événement RX, le relire pourrait valider un ancien paquet CRC.
    if (!hasReceivedPacket()) {
        _lastPacketRSSI = NAN;
        return RADIOLIB_ERR_RX_TIMEOUT;
    }
    return finishReceive(_radio.readData(data, len), "readData", data, len);
}

bool Radio::hasReceivedPacket() {
    const uint16_t irq = _radio.getIrqFlags();
#if defined(RADIO_SX1276)
    return (irq & ((RADIOLIB_SX127X_FLAG_PAYLOAD_READY | RADIOLIB_SX127X_FLAG_FIFO_OVERRUN) << 8)) != 0;
#else
    return (irq & (RADIOLIB_SX126X_IRQ_RX_DONE | RADIOLIB_SX126X_IRQ_CRC_ERR
                   | RADIOLIB_SX126X_IRQ_HEADER_ERR)) != 0;
#endif
}

int16_t Radio::finishReceive(int16_t result, const char* operation, const uint8_t* data, size_t requestedLength) {
    const bool packetRead = result == RADIOLIB_ERR_NONE || result == RADIOLIB_ERR_CRC_MISMATCH;
    if (packetRead) _lastActivityMs = millis();
    if (result == RADIOLIB_ERR_NONE) {
        _hasValidReception = true;
        _lastValidReceptionMs = _lastActivityMs;
    }
    // Relever le RSSI avant le prochain réarmement.
    _lastPacketRSSI = packetRead ? _radio.getRSSI() : NAN;
#if defined(RADIO_SX1276)
    if(result == RADIOLIB_ERR_CRC_MISMATCH) {
        logs.addLogf("RADIO", "[RX][CRC_ERROR][mode=hardware][chip=SX1276][len=%u][IRQ=0x%04X][RSSI=%.1f dBm]",
                     static_cast<unsigned>(_radio.lastRxLength), static_cast<unsigned>(_radio.lastRxIrq), _lastPacketRSSI);
        logRadioCrcData(_radio.raw + 1, _radio.lastRxLength, "CRC_DATA");
    }
#else
    if (result == RADIOLIB_ERR_NONE && _radio.crcResult.status == RadioCrc::Status::Repaired) {
        logs.addLogf("RADIO", "[RX][CRC_REPAIRED][len=%u][bit=%u][zero=%+d][edits=%u][RSSI=%.1f dBm]",
                     static_cast<unsigned>(_radio.lastRxLength),
                     static_cast<unsigned>(_radio.crcResult.bit),
                     static_cast<int>(_radio.crcResult.adjustment),
                     static_cast<unsigned>(_radio.crcResult.correctedBits), _lastPacketRSSI);
        logRadioCrcData(_radio.raw, _radio.rawLength, "CRC_RAW");
    }
    if (result == RADIOLIB_ERR_CRC_MISMATCH) {
        const size_t packetLength = _radio.lastRxLength;
        const size_t capturedLength = requestedLength != 0 && requestedLength < packetLength
            ? requestedLength : packetLength;
        const uint16_t irq = _radio.lastRxIrq;
        logs.addLogf("RADIO", "[RX][CRC_ERROR][code=%d][len=%u][captured=%u][RSSI=%.1f dBm][via=%s][IRQ=0x%04X][RX_DONE=%u][CRC_ERR=%u][HEADER_ERR=%u][RX_OFFSET=%u]",
                     result, static_cast<unsigned>(packetLength), static_cast<unsigned>(capturedLength),
                     _lastPacketRSSI, operation, static_cast<unsigned>(irq),
                     (irq & RADIOLIB_SX126X_IRQ_RX_DONE) ? 1U : 0U,
                     (irq & RADIOLIB_SX126X_IRQ_CRC_ERR) ? 1U : 0U,
                     (irq & RADIOLIB_SX126X_IRQ_HEADER_ERR) ? 1U : 0U,
                     static_cast<unsigned>(_radio.lastRxOffset));
        logRadioCrcData(data, capturedLength);
        logs.addLogf("RADIO", "[RX][CRC_CHECK][mode=software][status=%s][rawlen=%u]",
                     RadioCrc::statusName(_radio.crcResult.status), static_cast<unsigned>(_radio.rawLength));
        logRadioCrcData(_radio.raw, _radio.rawLength, "CRC_RAW");
    }
#endif
    return result;
}

#if defined(WIFI_LORA_32_V4) && (defined(USE_KCT8103L_PA) || defined(USE_GC1109_PA))
namespace {
constexpr uint8_t FEM_POWER_PIN = GPIO_NUM_7;
constexpr uint8_t FEM_ENABLE_PIN = GPIO_NUM_2;

void resetFem(uint8_t controlPin) {
    pinMode(controlPin, OUTPUT);
    digitalWrite(controlPin, LOW);
    pinMode(FEM_ENABLE_PIN, OUTPUT);
    digitalWrite(FEM_ENABLE_PIN, LOW);
    pinMode(FEM_POWER_PIN, OUTPUT);
    digitalWrite(FEM_POWER_PIN, LOW);
    delay(20);
    digitalWrite(FEM_POWER_PIN, HIGH);
    digitalWrite(FEM_ENABLE_PIN, HIGH);
    delay(5);
}
#if defined(USE_KCT8103L_PA)
constexpr uint8_t KCT8103L_CTX_PIN = GPIO_NUM_5;
#endif
#if defined(USE_GC1109_PA)
constexpr uint8_t GC1109_TX_EN_PIN = GPIO_NUM_46;
const uint32_t gc1109RfSwitchPins[Module::RFSWITCH_MAX_PINS] = {
    GC1109_TX_EN_PIN, RADIOLIB_NC, RADIOLIB_NC, RADIOLIB_NC, RADIOLIB_NC
};
const Module::RfSwitchMode_t gc1109RfSwitchTable[] = {
    { Module::MODE_IDLE, { LOW } },
    { Module::MODE_RX,   { LOW } },
    { Module::MODE_TX,   { HIGH } },
    END_OF_MODE_TABLE,
};
#endif
}
#endif

Radio::Radio() : _radio(new Module(RADIO_NSS, RADIO_IRQ, RADIO_RST, RADIO_GPIO)) {}

void Radio::init(float rxBandwidth, bool lnaBypass) {
    (void)lnaBypass;
    _txConfigured = false;
    static bool s_bootInitialized = false;
#if defined(ESP_PLATFORM)
    const bool powerOnReset = esp_reset_reason() == ESP_RST_POWERON;
#else
    const bool powerOnReset = false;
#endif
    const bool coldBoot = !s_bootInitialized && powerOnReset;
    const bool restart = !s_bootInitialized && !powerOnReset;
    s_bootInitialized = true;
    _dutyCycle.restore(coldBoot, dutyClockMs(), restart);
#if defined(RADIO_SX1276)
    SPI.begin(RADIO_SCK, RADIO_MISO, RADIO_MOSI, RADIO_NSS);
#endif
#if defined(WIFI_LORA_32_V4) && defined(USE_KCT8103L_PA)
    resetFem(KCT8103L_CTX_PIN);
    // PA_CTX high selects RX bypass when DIO2 is low, and TX when DIO2 is
    // high. beginFSK() configures the SX1262 to control DIO2 automatically.
    const uint32_t rfSwitchPins[Module::RFSWITCH_MAX_PINS] = {
        KCT8103L_CTX_PIN, RADIOLIB_NC, RADIOLIB_NC, RADIOLIB_NC, RADIOLIB_NC
    };
    // RadioLib keeps a reference to this table: it must outlive init().
    static const Module::RfSwitchMode_t rfSwitchTable[] = {
        { Module::MODE_IDLE, { LOW } },
        { Module::MODE_RX,   { HIGH } },
        { Module::MODE_TX,   { HIGH } },
        END_OF_MODE_TABLE,
    };
    if (lnaBypass) {
        _radio.setRfSwitchTable(rfSwitchPins, rfSwitchTable);
    } else {
        // RX : GPIO5 LOW (LNA actif). TX : GPIO5 HIGH (PA actif).
        _radio.setRfSwitchPins(RADIOLIB_NC, KCT8103L_CTX_PIN);
    }
    info("[RADIO] KCT8103L : bypass du LNA %s en réception.", lnaBypass ? "activé" : "désactivé");
#endif
#if defined(WIFI_LORA_32_V4) && defined(USE_GC1109_PA)
    resetFem(GC1109_TX_EN_PIN);
    _radio.setRfSwitchTable(gc1109RfSwitchPins, gc1109RfSwitchTable);
    info("[RADIO] GC1109 : FEM alimenté, TX_EN sur GPIO%d.", GC1109_TX_EN_PIN);
#endif

    // beginFSK() réinitialise déjà la puce radio (SX1262 / SX1276).
    const int16_t initResult = _radio.beginFSK();
    if(initResult != RADIOLIB_ERR_NONE) {
        error("[RADIO] Échec initialisation FSK : %d", initResult);
        return;
    }
    const int16_t freqResult = _radio.setFrequency(868.96);
    const int16_t brResult = _radio.setBitRate(25.0);
    const int16_t devResult = _radio.setFrequencyDeviation(50.0);
    const int8_t txPowerDbm = RadioSettings::defaultTxPowerDbm();
    const int16_t powerResult = _radio.setOutputPower(txPowerDbm);
    if (freqResult != RADIOLIB_ERR_NONE || brResult != RADIOLIB_ERR_NONE || devResult != RADIOLIB_ERR_NONE) {
        error("[RADIO] Échec configuration modem TX (freq=%d, debit=%d, dev=%d) : émission désactivée.",
              freqResult, brResult, devResult);
    } else if (powerResult != RADIOLIB_ERR_NONE) {
        error("[RADIO] Échec configuration puissance TX %d dBm (%d) : émission désactivée.",
              static_cast<int>(txPowerDbm), powerResult);
    } else {
        _txConfigured = true;
        info("[RADIO] Puissance TX configurée : %d dBm%s.", static_cast<int>(txPowerDbm),
             RadioSettings::hasExternalPa() ? " (PA externe actif, <= 25 mW PAR)" : "");
    }
    if (!RadioSettings::validRxBandwidth(rxBandwidth)) rxBandwidth = RadioSettings::DEFAULT_RX_BANDWIDTH;
    const int16_t bandwidthResult = _radio.setRxBandwidth(rxBandwidth);
    if (bandwidthResult != RADIOLIB_ERR_NONE) {
        error("[RADIO] Échec configuration bande RX %.1f kHz : %d", rxBandwidth, bandwidthResult);
    } else {
        info("[RADIO] Bande RX configurée : %.1f kHz.", rxBandwidth);
    }
    _radio.setPreambleLength(16);
#if defined(RADIO_SX1276)
    info("[RADIO] SX1276 : longueur variable, %u octets max, CRC matériel CCITT.", MAX_RX_PACKET_LENGTH);
#else
    info("[RADIO] RX brut : %u octets, données : %u max, CRC logiciel et réparation unique.",
         static_cast<unsigned>(RadioCrc::RAW_LENGTH), MAX_RX_PACKET_LENGTH);
#endif
}
