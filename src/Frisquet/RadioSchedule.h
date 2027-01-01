#pragma once
#include <TimeLib.h>
#include <Arduino.h>

// Créneaux basés sur l'heure chaudière, ou sur le démarrage avant synchronisation.
// Une tentative par créneau, même en cas d'échec ; pas de rattrapage en rafale.
class RadioSchedule {
public:
    static constexpr uint8_t physicalWakeCount = 4;
    // Ouvertures nominales mesurées sur l'horloge chaudière : 02:12,5 puis toutes les 144 s.
    static constexpr uint32_t physicalWakeOpeningMs(uint8_t index) { return 132500UL + 144000UL * index; }
    static constexpr uint32_t z1NominalStatusPhaseMs = 11650UL;
    static constexpr int32_t maxFineWakeShiftMs = 2000;
    static constexpr uint32_t z1FineValidityMs = 25UL * 60UL * 1000UL;
    static constexpr uint32_t clockFineValidityMs = 40UL * 60UL * 1000UL;
    // Une lecture coopérative peut attendre 5 × (30 + 5 × 408) ms.
    static constexpr uint32_t readLeadTime = 12;
    static constexpr uint32_t clockRefreshPeriodMs = 35UL * 60UL * 1000UL;

    static bool recordClockSync(uint32_t epochSeconds, uint32_t atMillis,
                                int32_t& driftMsOut, uint32_t& elapsedMsOut) {
        expireReferences(atMillis);
        auto& s = clockSync();
        bool hadPrevious = false;
        int64_t diff = 0;
        const bool hadSync = s.valid;
        if (hadSync) {
            const uint32_t elapsed = atMillis - s.atMs;
            diff = static_cast<int64_t>(s.epoch) * 1000LL + static_cast<int64_t>(elapsed)
                - static_cast<int64_t>(epochSeconds) * 1000LL;
            if (diff > -3600000LL && diff < 3600000LL) {
                hadPrevious = true;
                driftMsOut = static_cast<int32_t>(diff);
                elapsedMsOut = elapsed;
            }
        }
        s = {epochSeconds, atMillis, true, true, false};
        // Conserver l'instant du statut Z1 lors d'une resynchronisation normale (arrondi
        // BCD ±1 s) ; ne l'effacer qu'en cas de saut d'horloge significatif (>= 5 s).
        if (hadSync && (diff <= -5000LL || diff >= 5000LL)) clearZ1PeriodicStatus();
        return hadPrevious;
    }

    static void resetClockSync() {
        clockSync() = ClockSync{};
        clearZ1PeriodicStatus();
    }

    static bool validPeriodicStatusPhase(uint8_t zone, uint32_t phaseMs) {
        switch (zone) {
            case 1: return phaseMs >= 8000UL && phaseMs <= 17000UL;
            case 2: return phaseMs >= 24000UL && phaseMs <= 62000UL;
            case 3: return phaseMs >= 48000UL && phaseMs <= 100000UL;
            default: return false;
        }
    }

    static void recordZ1PeriodicStatus(uint32_t receptionMillis) {
        z1Sync() = {static_cast<uint32_t>(::now()), receptionMillis, true};
    }

    static void clearZ1PeriodicStatus() { z1Sync() = Z1Sync{}; }

    static bool hasFineWakeReference(uint32_t nowMillis) {
        if (timeStatus() == timeNotSet) return false;
        expireReferences(nowMillis);
        return z1Sync().valid || !clockSync().valid || clockSync().fine;
    }

    static uint64_t wakeOpeningBoilerMs(uint32_t idReveil, uint32_t nowMillis) {
        expireReferences(nowMillis);
        int32_t shift = 0;
        if (z1Sync().valid) {
            // Exprimer le statut Z1 dans le repère courant de boilerTimeMs() pour
            // annuler le pas d'arrondi BCD de la réponse A029 reçue ~60 ms après.
            const int32_t delta = static_cast<int32_t>(clockPhaseMsAt(z1Sync().atMs, nowMillis))
                - static_cast<int32_t>(z1NominalStatusPhaseMs);
            shift = delta < -maxFineWakeShiftMs ? -maxFineWakeShiftMs
                : (delta > maxFineWakeShiftMs ? maxFineWakeShiftMs : delta);
        }
        const uint64_t base = static_cast<uint64_t>(idReveil / physicalWakeCount) * 600000ULL
            + physicalWakeOpeningMs(static_cast<uint8_t>(idReveil % physicalWakeCount));
        return static_cast<uint64_t>(static_cast<int64_t>(base) + shift);
    }

    static bool clockNeedsSync(uint32_t nowMillis) {
        if (timeStatus() == timeNotSet) return true;
        expireReferences(nowMillis);
        return clockSync().valid && clockSync().stale;
    }

    static uint64_t boilerTimeMs(uint32_t nowMillis = millis()) {
        if (timeStatus() == timeNotSet) return nowMillis;
        const uint32_t sec = static_cast<uint32_t>(::now());
        const auto& s = clockSync();
        if (s.valid) {
            const uint64_t estMs = static_cast<uint64_t>(s.epoch) * 1000ULL + uint32_t(nowMillis - s.atMs);
            const int64_t skew = static_cast<int64_t>(estMs / 1000ULL) - static_cast<int64_t>(sec);
            if (skew >= -2 && skew <= 2) return estMs;
        }
        return static_cast<uint64_t>(sec) * 1000ULL;
    }

    static uint32_t clockPhaseMsAt(uint32_t atMillis, uint32_t nowMillis) {
        const int64_t t = static_cast<int64_t>(boilerTimeMs(nowMillis))
            + static_cast<int32_t>(atMillis - nowMillis);
        const int64_t mod = t % 600000LL;
        return static_cast<uint32_t>(mod < 0 ? mod + 600000LL : mod);
    }

    static uint32_t clockSeconds() {
        return timeStatus() == timeNotSet ? millis() / 1000UL : ::now();
    }

    static bool physicalWakeReserved(uint32_t seconds) {
        const uint32_t phaseMs = (seconds % 600UL) * 1000UL;
        for (uint8_t index = 0; index < physicalWakeCount; ++index) {
            const uint32_t openingMs = physicalWakeOpeningMs(index);
            if (phaseMs >= openingMs - 3500UL - readLeadTime * 1000UL && phaseMs < openingMs + 5500UL)
                return true;
        }
        return false;
    }

    static bool quietWindow(uint32_t seconds) {
        const uint32_t phase = seconds % 600;
        // Protéger les émissions périodiques des satellites avec une marge.
        return phase < 150 || phase >= 570;
    }

    bool due(uint32_t period, uint32_t offset) {
        return dueAt(clockSeconds(), millis(), period, offset);
    }

    bool dueAt(uint32_t seconds, uint32_t uptime, uint32_t period, uint32_t offset) {
        if (quietWindow(seconds)) return false;
        return dueWindowAt(seconds, uptime, period, offset, 10);
    }

    // La sonde a son propre créneau dans la fenêtre de silence des lectures.
    // HH:x9:49 à HH:x9:58, sans déplacer les autres émissions périodiques.
    bool dueOutdoorTemperature() {
        return dueOutdoorTemperatureAt(clockSeconds(), millis());
    }

    bool dueOutdoorTemperatureAt(uint32_t seconds, uint32_t uptime) {
        return dueWindowAt(seconds, uptime, 600, 589, 10);
    }

    static bool satelliteWindow(uint32_t seconds, uint8_t zone) {
        const auto slot = satelliteSlot(zone);
        const uint32_t phase = seconds % 600;
        return phase >= slot.start && phase < slot.end;
    }

    static uint32_t satelliteWindowEnd(uint8_t zone) {
        return satelliteSlot(zone).end;
    }

    bool dueSatellite(uint8_t zone) {
        return dueSatelliteAt(clockSeconds(), millis(), zone);
    }

    bool dueSatelliteAt(uint32_t seconds, uint32_t uptime, uint8_t zone) {
        const auto slot = satelliteSlot(zone);
        return dueWindowAt(seconds, uptime, 600, slot.start, slot.end - slot.start);
    }

private:
    struct ClockSync {
        uint32_t epoch, atMs;
        bool valid, fine, stale;
    };

    struct Z1Sync {
        uint32_t epoch, atMs;
        bool valid;
    };

    static bool wallExpired(uint32_t refEpoch, uint32_t limitMs) {
        return timeStatus() != timeNotSet
            && uint32_t(static_cast<uint32_t>(::now()) - refEpoch + 5UL) > limitMs / 1000UL + 10UL;
    }

    static void expireReferences(uint32_t nowMillis) {
        auto& z = z1Sync();
        if (z.valid && (timeStatus() == timeNotSet || uint32_t(nowMillis - z.atMs) > z1FineValidityMs
            || wallExpired(z.epoch, z1FineValidityMs))) z.valid = false;
        auto& s = clockSync();
        if (!s.valid) return;
        if (uint32_t(nowMillis - s.atMs) >= clockRefreshPeriodMs || wallExpired(s.epoch, clockRefreshPeriodMs))
            s.stale = true;
        if (s.fine && (uint32_t(nowMillis - s.atMs) > clockFineValidityMs || wallExpired(s.epoch, clockFineValidityMs)))
            s.fine = false;
    }

    static ClockSync& clockSync() {
        static ClockSync sync = {};
        return sync;
    }

    static Z1Sync& z1Sync() {
        static Z1Sync sync = {};
        return sync;
    }

    struct SatelliteSlot {
        uint32_t start;
        uint32_t end;
    };

    static SatelliteSlot satelliteSlot(uint8_t zone) {
        // La fin du créneau Z1 coïncide avec le début du créneau Z2.
        constexpr SatelliteSlot slots[] = {{14, 36}, {36, 60}, {72, 96}};
        if (zone < 1 || zone > 3) return {0, 0};
        return slots[zone - 1];
    }

    bool dueWindowAt(uint32_t seconds, uint32_t uptime, uint32_t period, uint32_t offset, uint32_t width) {
        if (period == 0 || offset >= period) return false;
        const uint32_t phase = seconds % period;
        if (phase < offset || phase - offset >= width) return false;
        // Empêcher une deuxième tentative dans le créneau et les doublons lors
        // d'une correction de l'heure. La soustraction résiste au wrap de millis().
        if (_attempted && (seconds / period == _lastCycle ||
            uptime - _lastAttempt < (period - width) * 1000UL)) return false;
        _attempted = true;
        _lastAttempt = uptime;
        _lastCycle = seconds / period;
        return true;
    }

    bool _attempted = false;
    uint32_t _lastAttempt = 0;
    uint32_t _lastCycle = 0;
};
