#pragma once
#include <stddef.h>
#include <stdint.h>

namespace RadioSettings {
#if defined(BOARD_TTGO_LORA32)
constexpr float DEFAULT_RX_BANDWIDTH = 250.0f;
static constexpr float RX_BANDWIDTHS[] = {
    2.6f, 3.1f, 3.9f, 5.2f, 6.3f, 7.8f, 10.4f, 12.5f, 15.6f,
    20.8f, 25.0f, 31.3f, 41.7f, 50.0f, 62.5f, 83.3f, 100.0f,
    125.0f, 166.7f, 200.0f, 250.0f
};
#else
constexpr float DEFAULT_RX_BANDWIDTH = 234.3f;

// Valeurs discrètes acceptées par RadioLib pour le modem GFSK du SX1262 (kHz).
static constexpr float RX_BANDWIDTHS[] = {
    4.8f, 5.8f, 7.3f, 9.7f, 11.7f, 14.6f, 19.5f, 23.4f, 29.3f,
    39.0f, 46.9f, 58.6f, 78.2f, 93.8f, 117.3f, 156.2f, 187.2f,
    234.3f, 312.0f, 373.6f, 467.0f
};

#endif
constexpr bool DEFAULT_LNA_BYPASS = true;

// Sous-bande 868,7–869,2 MHz (868,96 MHz, ERC/REC 70-03 h1.5 / EN 300 220-2) :
// <= 25 mW PAR (+14 dBm PAR) et rapport cyclique TX 0,1 % (3,6 s par heure continue).
// 61 tranches d'une minute conservent la minute la plus ancienne tant qu'elle chevauche
// la fenêtre continue de 3 600 s ; 1,2 s/h restent réservées hors salves de zone.
constexpr uint32_t MAX_HOURLY_AIRTIME_US = 3600000UL;
constexpr uint32_t ZONE_BURST_RESERVE_US = 1200000UL;
constexpr uint32_t DUTY_CYCLE_BUCKET_MS = 60000UL;
constexpr uint8_t DUTY_CYCLE_BUCKETS = 61;
constexpr uint32_t DUTY_CYCLE_MAGIC = 0x4F465633UL;

// GFSK 25 kbit/s : préambule (2) + NetworkID (4) + longueur (1) + charge utile + CRC (2) = +9 octets à 320 µs/o.
inline constexpr uint32_t airtimeUs(size_t payloadLength) {
    return static_cast<uint32_t>(payloadLength + 9U) * 320UL;
}

inline constexpr bool hasExternalPa() {
#if defined(WIFI_LORA_32_V4) && (defined(USE_KCT8103L_PA) || defined(USE_GC1109_PA))
    return true;
#else
    return false;
#endif
}

inline constexpr int8_t defaultTxPowerDbm() {
    // Sur Heltec V4.3 (USE_KCT8103L_PA) ou compilation manuelle USE_GC1109_PA, un
    // atténuateur précède le PA (gain net ~11–13 dB selon Meshtastic) : 0 dBm vise
    // ~+11..+13 dBm (<= 25 mW PAR) ; sinon +10 dBm (V3, V4 USE_NONE_PA, LilyGo).
    return hasExternalPa() ? 0 : 10;
}

struct DutyCycleState {
    uint32_t magic;
    uint32_t bucketsUs[DUTY_CYCLE_BUCKETS];
    uint32_t bucketMs, lastClockMs, lastLogMs;
    uint8_t slot, started, logged, reserved;
    uint32_t checksum;
};

#if defined(ESP_PLATFORM)
extern DutyCycleState g_persistentDutyCycleState;
inline DutyCycleState& persistentDutyCycleState() { return g_persistentDutyCycleState; }
#else
inline DutyCycleState& persistentDutyCycleState() {
    static DutyCycleState state;
    return state;
}
#endif

class DutyCycleTracker {
public:
    static void resetForColdBoot() { clearState(persistentDutyCycleState()); }

    void restore(bool coldBoot, uint32_t nowMs, bool restart = true) {
        auto& s = persistentDutyCycleState();
        if (coldBoot || !validState(s)) {
            clearState(s);
            return;
        }
        // Un redémarrage logiciel dure 1 à 2 s : compter cet écart comme nul évite toute expiration anticipée.
        if (s.started) advance(nowMs, restart);
    }

    uint32_t rollingAirtimeUs(uint32_t nowMs) {
        advance(nowMs);
        return static_cast<uint32_t>(sumBuckets(persistentDutyCycleState()));
    }

    bool canTransmit(size_t payloadLength, uint32_t nowMs, uint32_t reserveUs = 0) {
        const uint32_t limitUs = reserveUs < MAX_HOURLY_AIRTIME_US ? (MAX_HOURLY_AIRTIME_US - reserveUs) : 0;
        return rollingAirtimeUs(nowMs) + airtimeUs(payloadLength) <= limitUs;
    }

    uint32_t recordedCount() const { return _recordedCount; }

    void record(size_t payloadLength, uint32_t nowMs) {
        advance(nowMs);
        auto& s = persistentDutyCycleState();
        s.bucketsUs[s.slot] += airtimeUs(payloadLength);
        s.checksum = computeChecksum(s);
        ++_recordedCount;
    }

    bool shouldLogRefusal(uint32_t nowMs) {
        advance(nowMs);
        auto& s = persistentDutyCycleState();
        if (s.logged) return false;
        s.logged = 1;
        s.lastLogMs = nowMs;
        s.checksum = computeChecksum(s);
        return true;
    }

private:
    static uint64_t sumBuckets(const DutyCycleState& s) {
        uint64_t sum = 0;
        for (uint8_t i = 0; i < DUTY_CYCLE_BUCKETS; ++i) sum += s.bucketsUs[i];
        return sum;
    }

    static uint32_t computeChecksum(const DutyCycleState& s) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&s);
        const size_t n = static_cast<size_t>(reinterpret_cast<const uint8_t*>(&s.checksum) - p);
        uint32_t h = 2166136261UL;
        for (size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619UL;
        return h;
    }

    static bool validState(const DutyCycleState& s) {
        return s.magic == DUTY_CYCLE_MAGIC && s.slot < DUTY_CYCLE_BUCKETS && s.started <= 1 && s.logged <= 1
            && s.checksum == computeChecksum(s)
            && sumBuckets(s) <= static_cast<uint64_t>(MAX_HOURLY_AIRTIME_US) * 4ULL;
    }

    static void clearState(DutyCycleState& s) {
        uint8_t* p = reinterpret_cast<uint8_t*>(&s);
        for (size_t i = 0; i < sizeof(s); ++i) p[i] = 0;
        s.magic = DUTY_CYCLE_MAGIC;
        s.checksum = computeChecksum(s);
    }

    void advance(uint32_t nowMs, bool zeroGap = false) {
        auto& s = persistentDutyCycleState();
        if (!validState(s)) clearState(s);
        if (!s.started) {
            s.started = 1;
            s.bucketMs = s.lastClockMs = nowMs;
            s.checksum = computeChecksum(s);
            return;
        }
        if (zeroGap || uint32_t(nowMs - s.lastClockMs) > 0x80000000UL) {
            const uint32_t shift = nowMs - s.lastClockMs;
            s.bucketMs += shift;
            s.lastLogMs += shift;
        }
        s.lastClockMs = nowMs;
        const uint32_t steps = uint32_t(nowMs - s.bucketMs) / DUTY_CYCLE_BUCKET_MS;
        for (uint32_t k = 0; k < steps && k < DUTY_CYCLE_BUCKETS; ++k) {
            s.slot = static_cast<uint8_t>((s.slot + 1U) % DUTY_CYCLE_BUCKETS);
            s.bucketsUs[s.slot] = 0;
        }
        s.bucketMs += steps * DUTY_CYCLE_BUCKET_MS;
        if (s.logged && uint32_t(nowMs - s.lastLogMs) >= DUTY_CYCLE_BUCKET_MS) s.logged = 0;
        s.checksum = computeChecksum(s);
    }

    uint32_t _recordedCount = 0;
};

inline bool validRxBandwidth(float value) {
    for (float allowed : RX_BANDWIDTHS) {
        if (value >= allowed - 0.001f && value <= allowed + 0.001f) return true;
    }
    return false;
}

inline bool supportsLnaBypass() {
#if defined(WIFI_LORA_32_V4) && defined(USE_KCT8103L_PA)
    return true;
#else
    return false;
#endif
}
}
