#include <algorithm>
#include "connect-model.h"
// App conserve son délai de 10 ms ; aucune autre attente n'est permise.
void delay(uint32_t ms) {
    assert(ms == 10);
    clockMs += ms;
}

#include "connect-declarations.inc"
#include "Frisquet/BoilerFirmware.h"
#include "connect-class.inc"
#include "connect-methods.inc"

void Connect::publishMqtt() {
    ++_chaudiere.publishes;
    _chaudiere.publishedModes.push_back(_chaudiere.mode);
}
void Connect::envoiZones() {
    ++_chaudiere.zoneWrites;
    _lastEnvoiZone = millis();
}
bool Connect::envoyerModeECS() {
    assert(!radio().busy());
    ++_chaudiere.writes;
    _chaudiere.lastSent = getModeECS();
    return true;
}
struct Service {
    unsigned calls = 0;
    void loop() { ++calls; }
    void pollObservation() {}
};
struct FrisquetManager {
    FrisquetRadio _radio;
    Config _cfg;
    MqttManager mqtt;
    Chaudiere boiler;
    Chaudiere& _chaudiere = boiler;
    Zone _zone1, _zone2, _zone3;
    Connect _connect{_radio, _cfg, mqtt, _zone1, _zone2, _zone3, boiler};
    Service _sondeExterieure, _satelliteZ1, _satelliteZ2, _satelliteZ3;
    unsigned dispatches = 0;
    void onRadioReceive() {
        ++dispatches;
        byte data[255];
        size_t n = sizeof(data);
        if (_radio.hasBufferedPacket())
            _radio.popBufferedPacket(data, n);
        else if (_radio.hasReceivedPacket())
            _radio.readData(data, 0);
        FrisquetRadio::receivedFlag = false;
    }
    void pollDetection() {}
    void loop();
};
struct App {
    Service _ota, portal, _mqtt;
    Service *_portal = &portal;
    FrisquetManager _frisquetManager;
    void loop();
};

#include "services-methods.inc"

using R = FrisquetRadio;
using Kind = Connect::ReadKind;
void put(std::vector<byte> &b, size_t offset, uint16_t n) {
    b[offset] = n >> 8;
    b[offset + 1] = n;
}
uint16_t address(const R &r) {
    auto &p = r.sent.back();
    return (p[6] << 8) | p[7];
}
Radio::Packet reply(const R &r) {
    auto &p = r.sent.back();
    R::RadioTrameHeader h, answer;
    memcpy(&h, p.data(), sizeof(h));
    h.answer(answer);
    size_t bytes = 2 * ((p[8] << 8) | p[9]);
    Radio::Packet result;
    result.data.resize(7 + bytes);
    memcpy(result.data.data(), &answer, sizeof(answer));
    result.data[6] = bytes;
    if (address(r) == 0x7541) {
        result.data[7] = p[0] == 0x84 ? 0x36 : 0x19;
        result.data[8] = 0x02;
        result.data[9] = 0;
        result.data[10] = 0x11;
    }
    if (address(r) == 0x79f2 || address(r) == 0x7aba) {
        put(result.data, 7, 215);
        put(result.data, 19, 205);
        put(result.data, 25, 1290);
    }
    if (address(r) == 0x7a18 || address(r) == 0x7ae0) {
        put(result.data, 25, 123);
        put(result.data, 27, 456);
    }
    if (address(r) == 0xa063 || address(r) == 0xa07b)
        for (unsigned i = 0; i < 12; ++i) {
            put(result.data, 7 + i * 4, address(r) == 0xa063 ? 10 : 20);
            put(result.data, 9 + i * 4, 2);
        }
    if (address(r) == 0xa0fc)
        result.data[8] = 9;
    if (address(r) == 0xa02e) {
        result.data[7] = 0x29; // Fonctionnement avec anomalie ; le jour n'est pas l'état.
        result.data[8] = 6;
    }
    return result;
}
void tick(FrisquetManager &m, uint32_t t) {
    clockMs = t;
    m.loop();
    assert(clockMs == t);
}
void answer(FrisquetManager &m, uint32_t t) {
    m._radio.packets.push_back(reply(m._radio));
    tick(m, t);
}
int main() {
    FrisquetRadio::receivedFlag = false;
    clockMs = 0;
    seconds = 0;
    FrisquetManager boot;
    boot._zone2.source = Zone::SOURCE::SATELLITE;
    tick(boot, 0);
    assert(boot._radio.busy() && boot._sondeExterieure.calls == 0);
    const uint16_t addresses[] = {0x7541, 0x79f2, 0xa02e, 0x7a18, 0xa063, 0xa07b, 0xa0fc};
    uint32_t start = 0;
    for (unsigned i = 0; i < 7; ++i) {
        tick(boot, start + 29);
        assert(boot._radio.sent.size() == i);
        tick(boot, start + 30);
        assert(address(boot._radio) == addresses[i]);
        answer(boot, start + 40);
        if (i < 6) {
            const uint32_t gap = 100;
            if (gap) {
                tick(boot, start + 40 + gap - 1);
                assert(!boot._radio.busy());
            }
            start += 40 + gap;
            tick(boot, start);
            assert(boot._radio.busy());
        }
    }
    assert(boot._connect._readKind == Kind::None && boot._radio.sent.size() == 7);
    assert(boot.boiler.statusKnown && boot.boiler.boilerStatus == 0x29);
    assert(boot._connect._boilerFirmware.directPower() &&
           boot._connect._boilerFirmware.build == 11);
    assert(boot._zone1.ambient == 21.5f && boot._zone1.setpoint == 20.5f &&
           boot._zone2.ambient == -999);
    assert(boot.boiler.outdoor == -999 && boot.boiler.heat == 456 && boot.boiler.consEcs == 123);
    assert(boot.boiler.annualHeat == 120 && boot.boiler.annualEcs == 24 &&
           boot.boiler.mode == Chaudiere::MODE_ECS::ECO);
    // L'année précédente remplit son cache sans remplacer les cumuls MQTT ci-dessus.
    const auto &previousYear = boot._connect.getConsommationsAnneePrecedente();
    assert(previousYear.disponibles && previousYear.chauffage[0] == 20 && previousYear.ecs[11] == 2);

    // Chaque modèle utilise sa destination et son décalage mémoire, y compris
    // après la lecture de version. Vérifier les dix octets réellement émis.
    for (byte boiler : {0x80, 0x84}) {
        FrisquetManager model;
        model._cfg.boiler = boiler;
        seconds = 0;
        tick(model, 0);
        // 0x84 = pompe à chaleur : pas de consommations (0x7AE0 n'en contient pas), puis ses blocs propres.
        const bool pac = boiler == 0x84;
        const std::vector<uint16_t> registers = pac
            ? std::vector<uint16_t>{0x7541, 0x7aba, 0xa02e, 0xa0fc, 0x7b70, 0x7aa8, 0x7b8c, 0x7ba8}
            : std::vector<uint16_t>{0x7541, 0x79f2, 0xa02e, 0x7a18, 0xa063, 0xa07b, 0xa0fc};
        const std::vector<byte> words = pac
            ? std::vector<byte>{2, 0x1c, 1, 1, 0x1c, 0x1c, 0x1c, 0x14}
            : std::vector<byte>{2, 0x1c, 1, 0x1c, 0x18, 0x18, 1};
        // Ni la version, ni l'année précédente, ni les blocs PAC ne passent par publishMqtt().
        const std::vector<unsigned> published = pac
            ? std::vector<unsigned>{0, 1, 2, 3, 3, 3, 3, 3}
            : std::vector<unsigned>{0, 1, 2, 3, 4, 4, 5};
        for (unsigned i = 0; i < registers.size(); ++i) {
            const uint32_t begin = i * 140;
            if (i) tick(model, begin);
            tick(model, begin + 30);
            const std::vector<byte> expected = {boiler, 0x7e, 55, byte(i + 1), 1, 3,
                byte(registers[i] >> 8), byte(registers[i]), 0, words[i]};
            assert(model._radio.sent.back() == expected);
            answer(model, begin + 40);
            assert(model.boiler.publishes == published[i]);
            assert(model._zone1.publishes == (i ? 1U : 0U));
            assert(model._zone2.publishes == (i ? 1U : 0U));
            assert(model._zone3.publishes == (i ? 1U : 0U));
        }
        assert(model._connect._readKind == Kind::None && !model._radio.busy());
        assert(model._zone1.ambient == 21.5f && model.boiler.heat == (pac ? -999 : 456));
        // Sur PAC, le bloc Information alimente aussi PompeAChaleur (le départ de la PAC vient de 0x7B78).
        assert(model.boiler.pacModel.blocs == (pac ? 5U : 0U));
        assert(model.boiler.statusKnown && model.boiler.boilerStatus == 0x29);
    }

    // PAC 30.00.0015 et version inconnue : blocs communs, sans lecture des blocs 36.xx.
    for (bool versionConnue : {true, false}) {
        FrisquetManager pac;
        pac._cfg.boiler = 0x84;
        seconds = 0;
        const std::vector<uint16_t> attendus = {0x7541, 0x7aba, 0xa02e, 0xa0fc, 0x7aa8};
        std::vector<uint16_t> adresses;
        for (uint32_t t = 0; t < 3000 && (adresses.size() < attendus.size() || pac._radio.busy()); t += 10) {
            tick(pac, t);
            if (pac._radio.sent.size() == adresses.size()) continue;
            const uint16_t a = address(pac._radio);
            adresses.push_back(a);
            auto p = reply(pac._radio);
            if (a == 0x7541) {
                p.data[7] = versionConnue ? 0x30 : 0xFA;
                p.data[8] = 0;
                p.data[10] = 0x15;
            }
            if (a == 0xa0fc) {
                assert(!pac._connect.canSendModeECS());
                pac._connect.handleModeEcsCommand("eco");
                assert(pac.boiler.writes == 0 && !pac._connect._modeEcsCommandPending);
                p.data[8] = 0xa8;
            }
            pac._radio.packets.push_back(p);
        }
        assert(adresses == attendus && pac._connect._readKind == Kind::None);
        assert(pac.boiler.mode == (versionConnue ? Chaudiere::MODE_ECS::STOP : Chaudiere::MODE_ECS::INCONNU));
        pac._connect.handleModeEcsCommand("eco");
        assert(pac.boiler.writes == (versionConnue ? 1U : 0U) && !pac._connect._modeEcsCommandPending);
        if (versionConnue) {
            assert(pac._connect.encodeModeECSForSend() == 0x88);
            assert(pac._connect.canSendModeECS());
        }
        seconds = 300;
        tick(pac, 160000); tick(pac, 160030);
        assert(pac._radio.sent.size() == attendus.size() + 1 && address(pac._radio) == 0x7aa8);
        answer(pac, 160040);
        seconds = 450;
        tick(pac, 161000); tick(pac, 161030);
        assert(pac._radio.sent.size() == attendus.size() + 2 && address(pac._radio) == 0xa0fc);
    }

    // La collecte périodique lit également A02E. Une réponse courte ne remplace
    // pas le statut et la deuxième tentative permet de récupérer l'anomalie.
    for (byte boiler : {0x80, 0x84}) {
        FrisquetManager periodic;
        periodic._cfg.boiler = boiler;
        periodic._connect._initialReadPending = false;
        // PAC : pas de lecture de son état pendant ce scénario.
        periodic._cfg.pacPoll = 600;
        periodic._connect._lastLecturePac = 180000;
        seconds = 180;
        tick(periodic, 180000); tick(periodic, 180030); answer(periodic, 180040);
        tick(periodic, 180140); tick(periodic, 180170);
        assert(address(periodic._radio) == 0xA02E && periodic._radio.sent.back()[9] == 1);
        auto shortReply = reply(periodic._radio); shortReply.data.resize(8);
        periodic._radio.packets.push_back(shortReply); tick(periodic, 180180);
        assert(!periodic.boiler.statusKnown);
        tick(periodic, 180280); tick(periodic, 180310); answer(periodic, 180320);
        assert(periodic._connect._readKind == Kind::None && periodic.boiler.boilerStatus == 0x29);
        // Au créneau suivant, la disparition de l'anomalie est récupérée aussi.
        seconds = 360;
        tick(periodic, 360000); tick(periodic, 360030); answer(periodic, 360040);
        tick(periodic, 360140); tick(periodic, 360170);
        auto recovery = reply(periodic._radio); recovery.data[7] = 0x28;
        periodic._radio.packets.push_back(recovery); tick(periodic, 360180);
        assert(periodic.boiler.boilerStatus == 0x28 && periodic._connect._readKind == Kind::None);
    }

    // PAC : état (0x7B70) et zone 1 (0x7AA8) lus dès que l'intervalle réglé est écoulé, minuterie résistante au
    // débordement de millis() ; jamais dans la fenêtre de silence des satellites, lus à sa sortie, sans rattrapage.
    for (uint32_t origine : {0U, UINT32_MAX - 1000U}) {
        FrisquetManager pac;
        pac._cfg.boiler = 0x84;
        pac._connect._boilerFirmware.known = true;
        pac._connect._boilerFirmware.major = 36;
        pac._connect._initialReadPending = false;
        pac._connect._lastLecturePac = origine;
        seconds = 200;
        tick(pac, origine + 149990);
        assert(pac._radio.sent.empty() && !pac._radio.busy());
        tick(pac, origine + 150000);
        tick(pac, origine + 150030);
        assert(pac._radio.sent.size() == 1 && address(pac._radio) == 0x7b70);
        answer(pac, origine + 150040);
        tick(pac, origine + 150140);
        tick(pac, origine + 150170);
        assert(pac._radio.sent.size() == 2 && address(pac._radio) == 0x7aa8);
        answer(pac, origine + 150180);
        assert(pac._connect._readKind == Kind::None && pac.boiler.pacModel.blocs == 2);
        // Intervalle compté depuis le début de la lecture précédente.
        tick(pac, origine + 299990);
        assert(pac._radio.sent.size() == 2 && !pac._radio.busy());
        tick(pac, origine + 300000);
        tick(pac, origine + 300030);
        assert(pac._radio.sent.size() == 3 && address(pac._radio) == 0x7b70);
    }
    {
        // Les refus de mémoire ne changent pas le profil identifié par 0x84.
        FrisquetManager pac;
        pac._cfg.boiler = 0x84;
        pac._connect._boilerFirmware.known = true;
        pac._connect._boilerFirmware.major = 36;
        pac._connect._initialReadPending = false;
        seconds = 200;
        size_t vus = 0;
        unsigned refus = 0;
        for (uint32_t t = 150000; t < 1200000; t += 10) {
            if (pac._radio.sent.size() > vus) {
                vus = pac._radio.sent.size();
                const uint16_t a = address(pac._radio);
                assert(a != 0x7ae0 && a != 0xa063 && a != 0xa07b);
                auto p = reply(pac._radio);
                if (a == 0x7b70) {
                    ++refus; p.data.resize(7); p.data[5] = 0x83; p.data[6] = 0x02;
                }
                pac._radio.packets.push_back(p);
            }
            tick(pac, t);
            assert(pac._cfg.heatPump());
        }
        assert(refus >= 6 && pac._cfg.saves == 0);
    }
    {
        FrisquetManager pac;
        pac._cfg.boiler = 0x84;
        pac._cfg.pacPoll = 60;
        pac._connect._boilerFirmware.known = true;
        pac._connect._boilerFirmware.major = 36;
        pac._connect._initialReadPending = false;
        // Échéance à 60 s, dans la fenêtre de silence (x9:30 à x2:30) : rien pendant trois minutes.
        for (uint32_t t = 60000; t < 239000; t += 1000) {
            seconds = 570 + (t - 60000) / 1000;
            assert(RadioSchedule::quietWindow(seconds));
            tick(pac, t);
        }
        assert(pac._radio.sent.empty());
        // Sortie de la fenêtre (x2:30) : une seule lecture, pas de rattrapage des échéances traversées.
        seconds = 750;
        tick(pac, 240000);
        tick(pac, 240030);
        assert(pac._radio.sent.size() == 1 && address(pac._radio) == 0x7b70);
        answer(pac, 240040);
        tick(pac, 240140);
        tick(pac, 240170);
        answer(pac, 240180);
        for (uint32_t t = 240190; t < 270000; t += 1000) {
            seconds = 750 + (t - 240000) / 1000;
            tick(pac, t);
        }
        assert(pac._radio.sent.size() == 2 && pac._connect._readKind == Kind::None);
    }
    // Sur chaudière, aucune lecture de PAC.
    {
        FrisquetManager chaudiere;
        chaudiere._connect._initialReadPending = false;
        seconds = 200;
        tick(chaudiere, 200000);
        assert(chaudiere._radio.sent.empty() && !chaudiere._radio.busy());
    }

    // Réponse au-delà de la première fenêtre de 408 ms, sur la première ou
    // la dernière émission autorisée. Les services progressent et la lecture
    // suivante utilise la bonne échelle de puissance ; sur PAC, il n'y a pas de puissance.
    for (byte boiler : {0x80, 0x84}) {
        for (unsigned transmission : {1U, 5U}) {
            App delayedVersion;
            auto &m = delayedVersion._frisquetManager;
            m._cfg.boiler = boiler;
            clockMs = seconds = 0;
            for (unsigned i = 0; i < 1100 && m._radio.sent.size() < transmission; ++i)
                delayedVersion.loop();
            assert(m._radio.sent.size() == transmission && address(m._radio) == 0x7541);
            for (unsigned i = 0; i < 60; ++i)
                delayedVersion.loop(); // 600 ms après l'émission, sans réponse
            assert(m._connect._readKind == Kind::Firmware && !m._connect._boilerFirmware.known);
            assert(m._radio.sent.size() == transmission);
            m._radio.packets.push_back(reply(m._radio));
            delayedVersion.loop();
            assert(m._connect._boilerFirmware.directPower() && m._radio.sent.size() == transmission);
            for (unsigned i = 0; i < 20 && m._radio.sent.size() == transmission; ++i)
                delayedVersion.loop();
            assert(m._radio.sent.size() == transmission + 1);
            assert(address(m._radio) == (boiler == 0x84 ? 0x7aba : 0x79f2));
            auto power = reply(m._radio);
            put(power.data, 41, 20);
            put(power.data, 43, 30);
            m._radio.packets.push_back(power);
            delayedVersion.loop();
            if (boiler == 0x84)
                assert(m.boiler.powerEcs == -999 && m.boiler.powerHeat == -999 && m.boiler.pacModel.blocs == 1);
            else
                assert(m.boiler.powerEcs == 20.0f && m.boiler.powerHeat == 30.0f);
            assert(delayedVersion._ota.calls == clockMs / 10 &&
                   delayedVersion.portal.calls == delayedVersion._ota.calls &&
                   delayedVersion._mqtt.calls == delayedVersion._ota.calls);
        }
    }

    // Silence complet : cinq émissions et cinq fenêtres de réception chacune,
    // puis libération de la radio. Le délai est borné, sans bloquer les services.
    App silentVersion;
    auto &versionTimeout = silentVersion._frisquetManager;
    clockMs = seconds = 0;
    silentVersion.loop();
    for (unsigned i = 0; i < 1100 && versionTimeout._connect._readKind == Kind::Firmware; ++i)
        silentVersion.loop();
    assert(versionTimeout._connect._readKind == Kind::Information && !versionTimeout._radio.busy());
    assert(versionTimeout._radio.sent.size() == 5 && !versionTimeout._connect._boilerFirmware.known);
    assert(clockMs >= 5 * (30 + 5 * 408) && clockMs < 10600);
    for (const auto &packet : versionTimeout._radio.sent)
        assert(packet == versionTimeout._radio.sent.front());
    assert(silentVersion._ota.calls == clockMs / 10 &&
           silentVersion.portal.calls == silentVersion._ota.calls &&
           silentVersion._mqtt.calls == silentVersion._ota.calls);

    // L'échec garde le repli historique et laisse poursuivre les lectures initiales.
    for (unsigned i = 0; i < 20 && versionTimeout._radio.sent.size() == 5; ++i)
        silentVersion.loop();
    assert(versionTimeout._radio.sent.size() == 6 && address(versionTimeout._radio) == 0x79f2);
    auto power = reply(versionTimeout._radio);
    put(power.data, 41, 200);
    put(power.data, 43, 300);
    versionTimeout._radio.packets.push_back(power);
    silentVersion.loop();
    assert(versionTimeout.boiler.powerEcs == 20.0f && versionTimeout.boiler.powerHeat == 30.0f);
    assert(boot._connect.applyInformation(power.data.data(), power.data.size()));
    assert(boot.boiler.powerEcs == 200.0f && boot.boiler.powerHeat == 300.0f);

    FrisquetManager invalidVersion;
    seconds = 0;
    tick(invalidVersion, 0);
    tick(invalidVersion, 30);
    auto invalid = reply(invalidVersion._radio);
    invalid.data[10] = 0xFA;
    invalidVersion._radio.packets.push_back(invalid);
    tick(invalidVersion, 40);
    assert(!invalidVersion._connect._boilerFirmware.known &&
           invalidVersion._radio.sent.size() == 1);
    FrisquetManager passiveVersion;
    passiveVersion._cfg.passive = true;
    seconds = 0;
    tick(passiveVersion, 0);
    assert(passiveVersion._radio.sent.empty() && !passiveVersion._radio.busy());

    FrisquetManager unassociated;
    unassociated._connect.association = 255;
    seconds = 0;
    tick(unassociated, 0);
    assert(unassociated._radio.sent.empty() && !unassociated._connect._boilerFirmware.known);
    assert(!unassociated._radio.busy());
    tick(unassociated, 30);
    assert(unassociated._radio.sent.empty() && !unassociated._radio.busy());

    // Au créneau de consommation, simuler un délai expiré puis une réussite. Chaque
    // passage dans App exécute OTA, HTTP et MQTT, y compris pendant la nouvelle tentative.
    App app;
    auto &m = app._frisquetManager;
    m._connect._initialReadPending = false;
    clockMs = 300000;
    seconds = 300;
    app.loop();
    app.loop();
    app.loop();
    app.loop();
    assert(address(m._radio) == 0x7a18);
    m._radio.packets.push_back(reply(m._radio));
    app.loop();
    for (unsigned i = 0; i < 100 && m._radio.sent.size() < 2; ++i)
        app.loop();
    assert(m._radio.sent.size() == 2);
    assert(address(m._radio) == 0xa063);
    const auto initialLoops = app._ota.calls;
    for (unsigned i = 0; i < 60; ++i)
        app.loop(); // dépasse un délai de réception de 408 ms
    assert(m._radio.sent.size() == 2 && !m._radio.readReady(ID_CONNECT));
    m._radio.packets.push_back(reply(m._radio));
    app.loop();
    assert(app._ota.calls - initialLoops == 61 && app._ota.calls == app.portal.calls &&
           app._ota.calls == app._mqtt.calls);
    assert(m.boiler.annualHeat == 120);
    for (unsigned i = 0; i < 100 && m._radio.sent.size() < 3; ++i)
        app.loop();
    assert(m._radio.sent.size() == 3 && address(m._radio) == 0xa07b);
    m._radio.packets.push_back(reply(m._radio));
    app.loop();
    assert(m._connect._readKind == Kind::None && m.boiler.annualHeat == 120);
    assert(m._connect.getConsommationsAnneePrecedente().chauffage[0] == 20);
    for (unsigned i = 0; i < 50; ++i)
        app.loop();
    assert(m._radio.sent.size() == 3); // aucune répétition du même créneau

    // Aucune réponse : deux tentatives externes, cinq émissions chacune, cinq réceptions par
    // émission.
    FrisquetManager absent;
    absent._connect._initialReadPending = false;
    absent.boiler.setEtatChaudiere(0x29);
    seconds = 180;
    tick(absent, 180000);
    for (unsigned i = 1; absent._connect._readKind != Kind::None && i < 5000; ++i)
        tick(absent, 180000 + i * 10);
    assert(absent._connect._readKind == Kind::None && absent._radio.sent.size() == 20);
    assert(absent._radio.sent[0][3] == 1 && absent._radio.sent[4][3] == 1 &&
           absent._radio.sent[5][3] == 2);
    tick(absent, clockMs + 10);
    assert(absent._radio.sent.size() == 20 && absent.boiler.publishes == 0);
    assert(absent.boiler.statusKnown && absent.boiler.boilerStatus == 0x29);
    assert(absent._connect._boilerReadSilent);
    // Tant que la machine ne répond pas, les collectes suivantes passent à 1 essai par registre
    // (2 trames pour Information + Status au lieu de 20), puis reviennent à la normale dès réponse.
    seconds = 360;
    tick(absent, 360000);
    for (unsigned i = 1; absent._connect._readKind != Kind::None && i < 2000; ++i)
        tick(absent, 360000 + i * 10);
    assert(absent._radio.sent.size() == 22 && absent._connect._boilerReadSilent);
    seconds = 480;
    tick(absent, 480000);
    tick(absent, 480030);
    answer(absent, 480040);
    assert(!absent._connect._boilerReadSilent);

    // Une suspension abandonne le résultat périmé ; la collecte initiale reprend
    // après libération, y compris si la version n'avait pas encore été décodée.
    for (unsigned phase = 0; phase < 4; ++phase) {
        FrisquetManager c;
        seconds = 0;
        tick(c, 0);
        if (phase)
            tick(c, 30);
        if (phase == 2) {
            c._radio.packets.push_back(reply(c._radio));
            c._radio.pollRead();
        }
        if (phase == 3)
            answer(c, 40);
        const auto sent = c._radio.sent.size();
        c._radio.suspend(R::Pause::HttpOta, true);
        tick(c, 10000);
        assert(c._connect._readKind == Kind::None && c._radio.sent.size() == sent);
        assert(c._connect._initialReadPending && c._radio.busy());
        c._radio.suspend(R::Pause::HttpOta, false);
        tick(c, 10010);
        tick(c, 10040);
        assert(address(c._radio) == 0x7541 && c._radio.sent.size() == sent + 1);
        assert(!c._connect._boilerFirmware.known);
        answer(c, 10050);
        assert(c._connect._boilerFirmware.directPower());
    }
    // Une lecture périodique annulée ne relance pas la collecte initiale terminée.
    {
        FrisquetManager c;
        c._connect._initialReadPending = false;
        seconds = 180;
        tick(c, 180000);
        tick(c, 180030);
        const auto sent = c._radio.sent.size();
        c._radio.cancelOperations();
        tick(c, 180040);
        assert(c._connect._readKind == Kind::None && c._radio.sent.size() == sent &&
               !c._radio.busy());
    }
    // L'API d'annulation directe invalide la collecte pendant la transaction
    // comme pendant l'intervalle libre entre deux lectures.
    for (unsigned phase = 0; phase < 4; ++phase) {
        FrisquetManager c;
        seconds = 0;
        tick(c, 0);
        if (phase) tick(c, 30);
        if (phase == 2) {
            c._radio.packets.push_back(reply(c._radio));
            clockMs = 40;
            c._radio.pollRead();
            assert(c._radio.readReady(ID_CONNECT));
        }
        if (phase == 3) answer(c, 40);
        c._radio.cancelRead();
        c._connect.pollReads();
        assert(c._connect._readKind == Kind::None && !c._radio.busy());
        assert(c._connect._initialReadPending);
        const uint32_t resume = clockMs + 10;
        tick(c, resume);
        tick(c, resume + 30);
        assert(address(c._radio) == 0x7541 && !c._connect._boilerFirmware.known);
    }
    for (unsigned change = 0; change < 5; ++change) {
        FrisquetManager c;
        seconds = 0;
        tick(c, 0);
        if (change == 0)
            c._cfg.enabled = false;
        if (change == 1)
            c._cfg.passive = true;
        if (change == 2)
            c._connect.association = 77;
        if (change == 3)
            c._connect.association = 255;
        if (change == 4)
            c._cfg.boiler = 0x84;
        clockMs = 30;
        c._connect.pollReads();
        assert(!c._radio.busy() && c._radio.sent.empty());
        c._cfg.enabled = true;
        c._cfg.passive = false;
        if (change == 3)
            c._connect.association = 55;
        tick(c, 40);
        tick(c, 70);
        assert(address(c._radio) == 0x7541);
        assert(c._radio.sent.back()[0] == c._cfg.boilerId());
    }

    // La dernière consigne ECS reste indépendante d’une réponse à une lecture antérieure.
    FrisquetManager ecs;
    ecs._connect._initialReadPending = false;
    seconds = 420; // L'ancien horaire ECS tombe pendant le réveil radio.
    tick(ecs, 420000);
    tick(ecs, 420030);
    assert(ecs._radio.sent.empty());
    seconds = 450;
    tick(ecs, 450000);
    tick(ecs, 450030);
    ecs._connect.handleModeEcsCommand("eco");
    ecs._connect.handleModeEcsCommand("max");
    assert(ecs.boiler.writes == 0);
    answer(ecs, 450040);
    assert(ecs.boiler.writes == 1 && ecs.boiler.lastSent == Chaudiere::MODE_ECS::MAX);
    assert(ecs.boiler.publishedModes == std::vector<Chaudiere::MODE_ECS>{Chaudiere::MODE_ECS::MAX});
    assert(ecs._connect._modeECSFrameBits == 1); // conserver les bits bruts pour l'envoi
    tick(ecs, 450050);
    assert(ecs.boiler.writes == 1);

    // Un réveil recalé d'après un statut radio peut différer de l'horloge.
    FrisquetManager reserve;
    reserve._connect._initialReadPending = false;
    seconds = 180;
    tick(reserve, 180000);
    tick(reserve, 180030);
    answer(reserve, 180040);
    reserve._zone3.radioReserved = true;
    reserve._connect.handleModeEcsCommand("eco");
    tick(reserve, 180140);
    assert(reserve._radio.sent.size() == 1 && !reserve._radio.busy());
    assert(reserve.boiler.writes == 0 && reserve._connect._readKind == Kind::Status);
    reserve._zone3.radioReserved = false;
    tick(reserve, 190000);
    assert(reserve.boiler.writes == 1);
    tick(reserve, 190010);
    tick(reserve, 190040);
    assert(reserve._radio.sent.size() == 2 && address(reserve._radio) == 0xA02E);

    // Une commande peut arriver pendant une lecture. Conserver la consigne demandée
    // et affichée pour chaque zone, tout en acceptant la température ambiante
    // mesurée. Les observations suivantes s'appliquent même sans envoi réussi.
    for (unsigned zoneNumber = 0; zoneNumber < 3; ++zoneNumber) {
        for (bool retry : {false, true}) {
            FrisquetManager pending;
            pending._connect._initialReadPending = false;
            seconds = 180;
            tick(pending, 180000);
            tick(pending, 180030);
            Zone *zones[] = {&pending._zone1, &pending._zone2, &pending._zone3};
            auto &zone = *zones[zoneNumber];
            zone.changed = 180035;
            zone.setpoint = 23.5f;
            uint32_t completed = 180040;
            if (retry) {
                // Une réponse malformée provoque la deuxième tentative externe.
                // Celle-ci doit conserver le contexte antérieur à la commande.
                auto invalid = reply(pending._radio);
                invalid.data[6] = 0;
                pending._radio.packets.push_back(invalid);
                tick(pending, 180040);
                tick(pending, 180140);
                tick(pending, 180170);
                assert(pending._radio.sent.size() == 2);
                completed = 180180;
            }
            answer(pending, completed);
            assert(zone.setpoint == 23.5f && zone.ambient != -999);
            // Sans envoi réussi, une lecture ultérieure doit quand même reprendre
            // la consigne observée : programmation absente ou configuration incomplète.
            pending._connect.startReads(Kind::Information, Kind::Information);
            tick(pending, completed + 30);
            answer(pending, completed + 40);
            assert(zone.setpoint != 23.5f);
            zone.sent = completed + 45;
            auto observed = reply(pending._radio);
            assert(pending._connect.applyInformation(observed.data.data(), observed.data.size()));
            assert(zone.setpoint != 23.5f);
        }
    }

    // Valider avant application : une réponse tronquée ou de longueur incohérente
    // laisse les valeurs intactes ; une nouvelle réponse valide les met à jour.
    FrisquetManager malformed;
    malformed._connect._initialReadPending = false;
    seconds = 300;
    tick(malformed, 300000);
    tick(malformed, 300030);
    auto bad = reply(malformed._radio);
    bad.data.resize(28);
    malformed._radio.packets.push_back(bad);
    tick(malformed, 300040);
    assert(malformed.boiler.heat == -999 && malformed._connect._readAttempts == 1);
    tick(malformed, 300139);
    assert(!malformed._radio.busy());
    tick(malformed, 300140);
    tick(malformed, 300170);
    answer(malformed, 300180);
    assert(malformed.boiler.heat == 456);
    auto good = reply(boot._radio);
    for (size_t n = 0; n < 9; ++n)
        assert(!boot._connect.applyEcs(good.data.data(), n));
    good.data[6] = 1;
    assert(!boot._connect.applyEcs(good.data.data(), good.data.size()));
    auto &annual = m._radio;
    auto monthly = reply(annual);
    for (size_t n = 0; n < 55; ++n)
        assert(!m._connect.setConsommationAnnuelle(monthly.data.data(), n));
    monthly.data[6] = 47;
    assert(!m._connect.setConsommationAnnuelle(monthly.data.data(), monthly.data.size()));

    // Aucun rattrapage hors créneau ; la collecte initiale consomme le créneau en cours.
    FrisquetManager quiet;
    quiet._connect._initialReadPending = false;
    seconds = 179;
    tick(quiet, 179000);
    seconds = 191;
    tick(quiet, 191000);
    assert(quiet._radio.sent.empty());
    for (unsigned slot : {180, 360, 480, 300, 450}) {
        FrisquetManager overlap;
        seconds = slot;
        const uint32_t base = slot * 1000;
        tick(overlap, base);
        tick(overlap, base + 30);
        for (unsigned i = 0; i < 7; ++i) {
            answer(overlap, base + 40 + i * 140);
            if (i < 6) {
                tick(overlap, base + 140 + i * 140);
                tick(overlap, base + 170 + i * 140);
            }
        }
        for (unsigned i = 980; i <= 1280; i += 10)
            tick(overlap, base + i);
        assert(overlap._connect._readKind == Kind::None && !overlap._radio.busy());
        assert(overlap._radio.sent.size() == 7 && !overlap._connect._initialReadPending);
    }

    // Entre deux lectures initiales, envoyer d'abord la commande ECS différée.
    FrisquetManager priority;
    seconds = 0;
    tick(priority, 0);
    tick(priority, 30);
    priority._connect.handleModeEcsCommand("max");
    priority._radio.packets.push_back(reply(priority._radio));
    clockMs = 40;
    priority._connect.pollReads();
    assert(priority._connect._modeEcsCommandPending);
    clockMs = 140;
    priority._connect.pollReads();
    assert(!priority._radio.busy() && priority.boiler.writes == 0);
    priority._connect.loop();
    assert(priority.boiler.writes == 1);
    priority._connect.pollReads();
    assert(priority._radio.busy());

    // Traiter un paquet déjà reçu avant de réserver la prochaine lecture,
    // qu'il soit signalé par IRQ, encore matériel ou déjà dans le tampon logiciel.
    for (unsigned queued = 0; queued < 3; ++queued) {
        FrisquetManager packet;
        seconds = 0;
        tick(packet, 0);
        tick(packet, 30);
        answer(packet, 40);
        if (queued == 0)
            R::receivedFlag = true;
        if (queued == 1)
            packet._radio.packets.push_back(reply(packet._radio));
        if (queued == 2) {
            R::RadioTrameHeader other;
            other.idMessage = 99;
            assert(packet._radio.beginObservation(8, other));
            packet._radio.packets.push_back(reply(packet._radio));
            clockMs = 340;
            packet._radio.pollObservation();
            packet._radio.cancelObservation();
            assert(packet._radio.hasBufferedPacket());
        }
        clockMs = 400;
        packet._connect.pollReads();
        assert(!packet._radio.busy());
        tick(packet, 410);
        assert(packet.dispatches == 1 && !packet._radio.busy());
        tick(packet, 420);
        assert(packet._radio.busy());
    }

    // Rattrapage coopératif 0xA02B : repli 0x80 → 0x84 sur PAC non encore identifiée,
    // et rejet d'une réponse portant une mauvaise association (56 != 55).
    {
        FrisquetManager unsynced;
        unsynced._cfg.known = false;
        unsynced._connect._initialReadPending = false;
        unsynced._connect._lastTentativeHorloge = 1000;
        clockState = timeNotSet;
        seconds = 0;
        tick(unsynced, 60000);
        assert(!unsynced._radio.busy());
        tick(unsynced, 61000);
        assert(unsynced._radio.busy());
        tick(unsynced, 61030);
        assert(address(unsynced._radio) == 0xA02B && unsynced._radio.sent.back()[0] == 0x80);
        // Une réponse d'une autre association (56 != 55) ne doit ni régler l'horloge ni confirmer 0x80.
        auto badAssoc = reply(unsynced._radio);
        badAssoc.data[2] = 56;
        memcpy(badAssoc.data.data() + 7, "\x26\x11\x19\x09\x50\x13", 6);
        unsynced._radio.packets.push_back(badAssoc);
        tick(unsynced, 61040);
        assert(unsynced._connect.datesRecues == 0 && clockState == timeNotSet && !unsynced._cfg.boilerIdKnown());
        // Deuxième tentative automatique sur l'identifiant alternatif 0x84 (PAC).
        tick(unsynced, 61140);
        assert(unsynced._radio.busy());
        tick(unsynced, 61170);
        assert(address(unsynced._radio) == 0xA02B && unsynced._radio.sent.back()[0] == 0x84);
        auto pacDate = reply(unsynced._radio);
        memcpy(pacDate.data.data() + 7, "\x26\x11\x19\x09\x50\x13", 6);
        unsynced._radio.packets.push_back(pacDate);
        tick(unsynced, 61180);
        assert(unsynced._connect.datesRecues == 1 && clockState == 1);
        assert(unsynced._cfg.boilerIdKnown() && unsynced._cfg.boilerId() == 0x84 && unsynced._cfg.saves == 1);
        // Le passage 0x80 → 0x84 relance immédiatement la découverte initiale PAC (0x7541..0x7BA8),
        // débloquant la télémétrie PAC étendue et les commandes ECS.
        assert(unsynced._connect._initialReadPending && unsynced._radio.busy());
        std::vector<uint16_t> pacInitRegs;
        const std::vector<uint16_t> expectedPacInit = {0x7541, 0x7aba, 0xa02e, 0xa0fc, 0x7b70, 0x7aa8, 0x7b8c, 0x7ba8};
        const size_t sentBeforeInit = unsynced._radio.sent.size();
        for (uint32_t t = 61190; t <= 64000 && (pacInitRegs.size() < expectedPacInit.size() || unsynced._radio.busy()); t += 10) {
            tick(unsynced, t);
            if (unsynced._radio.sent.size() == sentBeforeInit + pacInitRegs.size()) continue;
            assert(unsynced._radio.sent.back()[0] == 0x84);
            pacInitRegs.push_back(address(unsynced._radio));
            unsynced._radio.packets.push_back(reply(unsynced._radio));
        }
        assert(pacInitRegs == expectedPacInit && !unsynced._connect._initialReadPending);
        assert(unsynced._connect._boilerFirmware.extendedHeatPumpBlocks() && unsynced._connect.canSendModeECS());

        // Si ni 0x80 ni 0x84 ne répond, espacer les reprises à 300 s pour ménager le canal.
        FrisquetManager silent;
        silent._cfg.known = false;
        silent._connect._initialReadPending = false;
        silent._connect._lastTentativeHorloge = 1000;
        clockState = timeNotSet;
        for (uint32_t t = 61000; t <= 67000; t += 10) tick(silent, t);
        assert(!silent._radio.busy() && silent._connect._echecRepriseHorloge && silent._radio.sent.size() == 4);
        tick(silent, 61000 + 60000);
        assert(!silent._radio.busy() && silent._radio.sent.size() == 4);
        tick(silent, 61000 + 300000);
        assert(silent._radio.busy());

        // PAC déjà connue en 0x84 mais indisponible pendant tout le démarrage : dès que la
        // reprise 0xA02B aboutit, relancer une fois la collecte initiale pour découvrir le
        // firmware 36.xx, les blocs PAC étendus et l'écriture du mode ECS.
        FrisquetManager knownPacOffline;
        knownPacOffline._cfg.boiler = 0x84;
        knownPacOffline._cfg.known = true;
        clockState = timeNotSet;
        seconds = 0;
        uint32_t tEndBoot = 0;
        for (uint32_t t = 0; t <= 120000; t += 10) {
            tick(knownPacOffline, t);
            tEndBoot = t;
            if (!knownPacOffline._connect._initialReadPending && !knownPacOffline._radio.busy()) break;
        }
        assert(!knownPacOffline._connect._initialReadPending && !knownPacOffline._connect._boilerFirmware.known);
        assert(!knownPacOffline._connect.canSendModeECS());
        const size_t afterOfflineBoot = knownPacOffline._radio.sent.size();
        const uint32_t tDate = tEndBoot + 60000;
        tick(knownPacOffline, tDate);
        assert(knownPacOffline._radio.busy());
        tick(knownPacOffline, tDate + 30);
        assert(address(knownPacOffline._radio) == 0xA02B && knownPacOffline._radio.sent.back()[0] == 0x84);
        auto recoveredDate = reply(knownPacOffline._radio);
        memcpy(recoveredDate.data.data() + 7, "\x26\x11\x19\x09\x50\x13", 6);
        knownPacOffline._radio.packets.push_back(recoveredDate);
        tick(knownPacOffline, tDate + 40);
        assert(knownPacOffline._connect.datesRecues == 1 && knownPacOffline._connect._initialReadPending);
        std::vector<uint16_t> recoveredRegs;
        const size_t beforeRecoveryInit = knownPacOffline._radio.sent.size();
        for (uint32_t t = tDate + 50; t <= tDate + 4000 && (recoveredRegs.size() < expectedPacInit.size() || knownPacOffline._radio.busy()); t += 10) {
            tick(knownPacOffline, t);
            if (knownPacOffline._radio.sent.size() == beforeRecoveryInit + recoveredRegs.size()) continue;
            recoveredRegs.push_back(address(knownPacOffline._radio));
            knownPacOffline._radio.packets.push_back(reply(knownPacOffline._radio));
        }
        assert(recoveredRegs == expectedPacInit && !knownPacOffline._connect._initialReadPending);
        assert(knownPacOffline._connect._boilerFirmware.extendedHeatPumpBlocks() && knownPacOffline._connect.canSendModeECS());
        assert(afterOfflineBoot > 0);

        // Même reprise si la première réponse après l'indisponibilité au démarrage est la lecture
        // périodique Information (0x7ABA) suivie de Status (0xA02E) : la fin de Status ne doit
        // jamais annuler _initialReadPending armé par Information.
        FrisquetManager infoFirstPac;
        infoFirstPac._cfg.boiler = 0x84;
        infoFirstPac._cfg.known = true;
        clockState = 1;
        seconds = 0;
        bool pacOnline = false;
        size_t seenSent = 0;
        for (uint32_t t = 0; t <= 220000; t += 10) {
            seconds = t / 1000;
            tick(infoFirstPac, t);
            if (infoFirstPac._radio.sent.size() == seenSent) continue;
            seenSent = infoFirstPac._radio.sent.size();
            const uint16_t a = address(infoFirstPac._radio);
            if (!pacOnline && a == 0x7aba && t >= 175000) pacOnline = true;
            if (pacOnline) infoFirstPac._radio.packets.push_back(reply(infoFirstPac._radio));
        }
        assert(infoFirstPac._connect._boilerFirmware.extendedHeatPumpBlocks() && infoFirstPac._connect.canSendModeECS());

        // Redémarrage logiciel avec quota 0,1 % temporairement saturé, puis libération graduelle :
        // une première tranche expirée ne laisse passer que 0xA02B (Date) avant que 0x7541 (Firmware)
        // ne soit à nouveau refusé par ERR_DUTY_CYCLE ; dès que le quota suivant se libère, la
        // lecture périodique suivante doit encore pouvoir relancer 0x7541..0x7BA8.
        FrisquetManager quotaBootPac;
        quotaBootPac._cfg.boiler = 0x84;
        quotaBootPac._cfg.known = true;
        quotaBootPac._radio.txResult = R::ERR_DUTY_CYCLE;
        clockState = timeNotSet;
        seconds = 0;
        size_t quotaSeen = 0;
        unsigned allowedReads = 0;
        for (uint32_t t = 0; t <= 240000; t += 10) {
            if (t == 40000) allowedReads = 1; // 1 seule trame libre (consommée par 0xA02B Date)
            if (t == 120000) allowedReads = 100; // nouvelles tranches expirées
            quotaBootPac._radio.txResult = allowedReads > 0 ? 0 : R::ERR_DUTY_CYCLE;
            seconds = t / 1000;
            tick(quotaBootPac, t);
            if (quotaBootPac._radio.sent.size() == quotaSeen) continue;
            quotaSeen = quotaBootPac._radio.sent.size();
            if (allowedReads == 0) continue;
            --allowedReads;
            auto p = reply(quotaBootPac._radio);
            if (address(quotaBootPac._radio) == 0xa02b)
                memcpy(p.data.data() + 7, "\x26\x11\x19\x09\x50\x13", 6);
            quotaBootPac._radio.packets.push_back(p);
        }
        assert(quotaBootPac._connect._boilerFirmware.extendedHeatPumpBlocks() && quotaBootPac._connect.canSendModeECS());

        // Quota partiel sur un appareil répondant à tout sauf 0x7541 : si >= 1 trame 0x7541 est
        // déjà partie sur l'air avant qu'un réessai interne ne rencontre ERR_DUTY_CYCLE, la
        // séquence compte bien comme un essai sur l'air (plafond strict de 2 séquences par démarrage).
        FrisquetManager partialFirmwareQuota;
        partialFirmwareQuota._cfg.boiler = 0x84;
        partialFirmwareQuota._cfg.known = true;
        clockState = timeNotSet;
        seconds = 0;
        size_t partialSeen = 0;
        unsigned fwGroups = 0, fwFrames = 0;
        byte lastFwMsg = 0;
        bool erreurApresTx = false;
        for (uint32_t t = 0; t <= 1800000; t += 10) {
            seconds = t / 1000;
            tick(partialFirmwareQuota, t);
            if (partialFirmwareQuota._radio.sent.size() == partialSeen) continue;
            partialSeen = partialFirmwareQuota._radio.sent.size();
            const uint16_t a = address(partialFirmwareQuota._radio);
            const byte msg = partialFirmwareQuota._radio.sent.back()[3];
            if (a == 0x7541) {
                if (!fwFrames || msg != lastFwMsg) {
                    ++fwGroups;
                    lastFwMsg = msg;
                    // La 1re trame de chaque séquence a débité le quota.
                    if (fwGroups == 2) {
                        assert(partialFirmwareQuota._radio.txResult == -705);
                        assert(!partialFirmwareQuota._radio.postTxFailure);
                        erreurApresTx = true;
                    }
                    partialFirmwareQuota._radio.txResult = R::ERR_DUTY_CYCLE;
                } else {
                    partialFirmwareQuota._radio.txResult = 0;
                }
                ++fwFrames;
                continue;
            }
            partialFirmwareQuota._radio.txResult = 0;
            auto p = reply(partialFirmwareQuota._radio);
            if (a == 0xa02b) memcpy(p.data.data() + 7, "\x26\x11\x19\x09\x50\x13", 6);
            // 0x7AA8 termine la collecte initiale PAC sans version connue.
            // La lecture suivante (0x7541) échoue après émission, puis le quota refuse le nouvel essai.
            if (a == 0x7aa8 && fwGroups == 1) {
                partialFirmwareQuota._radio.txResult = -705;
                partialFirmwareQuota._radio.postTxFailure = true;
            }
            partialFirmwareQuota._radio.packets.push_back(p);
        }
        assert(erreurApresTx && fwGroups == 2U);

        // Cinq erreurs SPI avant émission (-705) pendant le démarrage (0 trame émise sur l'air)
        // préservent l'éligibilité à la découverte firmware dès que le bus radio répond à nouveau.
        FrisquetManager spiStartupFail;
        spiStartupFail._cfg.boiler = 0x84;
        spiStartupFail._cfg.known = true;
        spiStartupFail._radio.txResult = -705;
        clockState = timeNotSet;
        seconds = 0;
        size_t spiSeen = 0;
        for (uint32_t t = 0; t <= 120000; t += 10) {
            if (t == 200) spiStartupFail._radio.txResult = 0;
            seconds = t / 1000;
            tick(spiStartupFail, t);
            if (spiStartupFail._radio.sent.size() == spiSeen) continue;
            spiSeen = spiStartupFail._radio.sent.size();
            if (t < 200) continue;
            auto p = reply(spiStartupFail._radio);
            if (address(spiStartupFail._radio) == 0xa02b)
                memcpy(p.data.data() + 7, "\x26\x11\x19\x09\x50\x13", 6);
            spiStartupFail._radio.packets.push_back(p);
        }
        assert(spiStartupFail._connect._boilerFirmware.extendedHeatPumpBlocks() && spiStartupFail._connect.canSendModeECS());
    }

    puts("OK : démarrage et planification Connect, progression des services pendant les attentes, "
         "limites des tentatives, annulation, consigne ECS, bornes et absence de rattrapage");
}
