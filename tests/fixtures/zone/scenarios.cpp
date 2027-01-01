#include "materiel.h"
#include "Frisquet/HistoriqueVeille.h"
#include <sys/stat.h>
#include <unistd.h>
#include "Frisquet/StockageHistorique.h"
#include "ProgrammationPortail.h"
#include "Frisquet/ZoneProgram.h"
#include "Frisquet/Satellite.h"
#include <cassert>
#include <fstream>
#include <sstream>

const char* monterStockageHistorique() { return "."; }

namespace {
const char* const decouverte = "homeassistant/climate/openFrisio/thermostatZ1/config";
using Trame = std::vector<byte>;

JsonDocument lireJson(const String& message) {
    JsonDocument doc;
    assert(deserializeJson(doc, message) == DeserializationError::Ok);
    return doc;
}

struct ConnectDeTest : Connect {
    using Connect::Connect;
    using Connect::setIdMessage;
};

struct Banc {
    Client reseau;
    MqttManager mqtt{reseau};
    MqttDevice appareil;
    Config config;
    FrisquetRadio radio;
    Chaudiere chaudiere{mqtt, config};
    Zone z1{ID_ZONE_1, mqtt}, z2{ID_ZONE_2, mqtt}, z3{ID_ZONE_3, mqtt};
    ConnectDeTest connect{radio, config, mqtt, z1, z2, z3, chaudiere};

    uint32_t origine = 0;

    Banc() {
        Preferences::effacer();
        publications.clear();
        nombrePublications.clear();
        courtierDisponible = true;
        sujetRefuse.clear();
        delaiPublicationMqttMs = 0;
        rearmsRx = 0;
        RadioSettings::DutyCycleTracker::resetForColdBoot();
        emissions.clear();
        emissionsMs.clear();
        reception.clear();
        journal.clear();
        tempsMs = 0;
        heureConnue = false;
        heureChaudiere = 0;
        RadioSchedule::resetClockSync();
        appareil.deviceId = "openFrisio";
        appareil.baseTopic = "frisquet";
        mqtt.registerDevice(appareil);
    }
};

void verifierLectureArchiveVide() {
    Banc banc;
    banc.config.setNetworkID(NetworkID(8, 3, 0, 1));
    HistoriqueVeille archive;
    assert(archive.lire(banc.config) && !archive.mois && !archive.revision);
    const char* fichier = "veille-0803000180-0";
    std::ofstream(fichier) << "bloc incomplet";
    assert(!archive.lire(banc.config));
}

void verifierHistoriqueQuotidien() {
    Banc banc;
    CollecteVeille collecte;
    uint32_t receptionMs = 0;
    banc.config.setNetworkID(NetworkID(1, 2, 3, 4));
    banc.config.boilerId(0x80);
    HistoriqueVeille archive;
    auto jour = [](int an, int mois, int j) {
        std::tm t{};
        t.tm_year = an - 1900; t.tm_mon = mois - 1; t.tm_mday = j;
        return uint32_t(timegm(&t) / 86400);
    };
    auto recevoir = [&](uint32_t date, int16_t ch, int16_t ecs, uint32_t intervalle) {
        receptionMs += intervalle;
        collecte.recevoir(banc.config, {date, ch, ecs}, receptionMs);
        return collecte.traiter(banc.config, receptionMs);
    };
    auto relever = [&](int an, int mois, int j, int16_t ch, int16_t ecs) {
        return recevoir(jour(an, mois, j), ch, ecs, 3600000);
    };
    assert(archive.lire(banc.config) && !archive.mois);
    assert(relever(2024, 2, 29, -1, -1) && archive.lire(banc.config) && !archive.mois);
    assert(relever(2034, 2, 28, 99, 99));
    assert(archive.lire(banc.config) && !archive.mois);
    assert(relever(2024, 2, 29, 17, 0));
    assert(recevoir(jour(2024, 2, 29), 17, 0, 50));
    assert(archive.lire(banc.config) && !archive.mois);
    assert(relever(2024, 2, 29, 17, 0));
    assert(archive.lire(banc.config) && archive.mois == 2024*12+1 && archive.nbJours == 29);
    assert(archive.jours[28].ecs == 0 && !archive.jours[27].disponible());

    // En cas d'interruption, le temporaire ne remplace pas le fichier engagé.
    const char* temporaire = "veille-0102030480-4.tmp";
    assert(mkdir(temporaire, 0700) == 0);
    assert(relever(2024, 2, 29, 17, 0)); // Identique : aucune écriture.
    assert(!relever(2024, 2, 29, -1, 2));
    assert(archive.lire(banc.config) && archive.jours[28].ecs == 0);
    assert(rmdir(temporaire) == 0 && relever(2024, 2, 29, -1, 2));
    assert(archive.lire(banc.config) && archive.jours[28].chauffage == 17 && archive.jours[28].ecs == 2);

    // Le chemin utilisé par Connect ne touche pas au fichier pendant la réception.
    tempsMs = receptionMs;
    banc.chaudiere.setConsommationVeille(19, 4, jour(2024, 2, 29));
    banc.chaudiere.setConsommationVeille(50, 50, 0);
    assert(banc.chaudiere.historiqueEnAttente());
    assert(archive.lire(banc.config) && archive.jours[28].chauffage == 17);
    banc.chaudiere.traiterHistorique();
    assert(!banc.chaudiere.historiqueEnAttente());
    assert(archive.lire(banc.config) && archive.jours[28].chauffage == 19 && archive.jours[28].ecs == 4);
    assert(relever(2024, 2, 29, 17, 2));

    // Un saut isolé ne change ni le mois par défaut, ni les dix ans visibles.
    for (int an : {2025, 2034}) {
        assert(relever(an, 2, 1, 99, 99));
        assert(archive.lire(banc.config) && archive.mois == 2024*12+1);
        assert(archive.jours[28].chauffage == 17 && archive.jours[28].ecs == 2);
        assert(archive.lire(banc.config, an*12+1) && !archive.mois);
        assert(relever(2024, 2, 29, 17, 2));
    }
    assert(relever(2024, 3, 1, 8, 0));
    // Après redémarrage, retrouver le dernier jour sur disque. Deux vraies
    // lectures du même jour confirment une longue interruption de collecte.
    collecte = CollecteVeille{};
    assert(relever(2034, 2, 1, 23, 0));
    assert(archive.lire(banc.config) && archive.mois == 2024*12+2);
    assert(relever(2034, 2, 1, 23, 0));
    assert(relever(2024, 2, 29, 99, 99));
    assert(archive.lire(banc.config) && archive.jours[0].chauffage == 23);
    assert(archive.dernierMois - archive.premierMois == 119);
    assert(archive.lire(banc.config, 2024*12+1) && !archive.mois);
    assert(archive.lire(banc.config, 2024*12+2) && archive.jours[0].chauffage == 8);
    assert(archive.lire(banc.config, 2025*12+1) && archive.nbJours == 28 && !archive.jours[0].disponible());
    banc.config.setNetworkID(NetworkID(5, 6, 7, 8));
    assert(archive.lire(banc.config) && !archive.mois);
    banc.config.setNetworkID(NetworkID(1, 2, 3, 4));
    // Remplir dix années complètes, relire les 120 pages après réouverture.
    banc.config.setNetworkID(NetworkID(8, 7, 6, 5));
    const uint32_t debut = jour(2016, 3, 1), fin = jour(2026, 3, 1);
    for (uint32_t j = debut; j < fin; ++j)
        assert(recevoir(j, int16_t(j % 77), 0, 86400000));
    uint32_t relus = 0;
    for (int mois = 2016*12+2; mois <= 2026*12+1; ++mois) {
        HistoriqueVeille page;
        assert(page.lire(banc.config, mois) && page.mois == mois);
        assert(page.dernierMois - page.premierMois + 1 == 120);
        for (unsigned j = 0; j < page.nbJours; ++j, ++relus)
            assert(page.jours[j].chauffage == int((debut + relus) % 77) && page.jours[j].ecs == 0);
    }
    assert(relus == fin - debut);
    // Quand les dix emplacements de mars sont occupés, le plus ancien
    // est remplacé. Une correction isolée ne déloge aucun autre mois.
    assert(recevoir(fin, 51, 0, 3600000));
    assert(archive.lire(banc.config) && archive.mois == 2026*12+2);
    assert(archive.lire(banc.config, 2016*12+2) && !archive.mois);
    assert(archive.lire(banc.config, 2016*12+3) && archive.jours[0].disponible());

    for (int saut : {1, 10}) {
        banc.config.setNetworkID(NetworkID(9, 9, 9, saut));
        assert(relever(2026, 11, 21, 41, 0) && relever(2026, 11, 21, 41, 0));
        for (int h = 0; h < 3; ++h) assert(relever(2026+saut, 11, 21, 99, 3));
        assert(archive.lire(banc.config) && archive.mois == (2026+saut)*12+10);
        const auto revisionAvant = archive.revision;
        assert(relever(2026, 11, 21, 41, 0));
        assert(recevoir(jour(2026,11,21), 41, 0, 1799999));
        assert(archive.lire(banc.config) && archive.revision == revisionAvant);
        assert(recevoir(jour(2026,11,21), 41, 0, 1)); // Même valeur, nouvel ancrage durable.
        assert(archive.lire(banc.config) && archive.mois == 2026*12+10 && archive.revision > revisionAvant);
        for (int j = 22; j <= 24; ++j) assert(relever(2026, 11, j, 20+j, 3));
        collecte = CollecteVeille{};
        assert(relever(2026, 11, 25, 45, 0));
        assert(archive.lire(banc.config) && archive.nbJours == 25);
        for (int j = 21; j <= 25; ++j) assert(archive.jours[j-1].chauffage == 20+j);
        // Une correction dans le même mois peut aussi reculer la dernière journée.
        assert(relever(2026, 11, 23, 10, 4) && relever(2026, 11, 23, 10, 4));
        collecte = CollecteVeille{};
        assert(archive.lire(banc.config) && archive.nbJours == 23 && archive.jours[22].chauffage == 10);
    }
    // Une nouvelle association entre réception et sauvegarde ne déplace aucun relevé.
    collecte.recevoir(banc.config, {fin, 91, 92}, receptionMs);
    banc.config.setNetworkID(NetworkID(1, 2, 3, 4));
    assert(collecte.traiter(banc.config, receptionMs) && !collecte.enAttente());
    assert(archive.lire(banc.config) && archive.mois == 2034*12+1);
    std::ofstream("veille-0102030480-4", std::ios::trunc) << "format inconnu";
    assert(!archive.lire(banc.config) && !relever(2034, 2, 1, 14, 0));

    // Un fichier tronqué avant son marqueur reste intact en cas d’erreur.
    banc.config.setNetworkID(NetworkID(7, 0, 0, 7));
    assert(relever(2026, 11, 20, 7, 3) && relever(2026, 11, 20, 7, 3));
    const char* fichier = "veille-0700000780-6";
    struct stat etat{};
    assert(stat(fichier, &etat) == 0);
    const off_t tronque = etat.st_size - 2 * sizeof(uint32_t);
    assert(truncate(fichier, tronque) == 0);
    assert(!archive.lire(banc.config) && !relever(2026, 11, 21, 8, 0));
    assert(stat(fichier, &etat) == 0 && etat.st_size == tronque);
}


void initialiser(Zone& zone, Zone::SOURCE source) {
    zone.setSource(source);
    zone.setPilotageActif(true);
    zone.begin();
    zone.setTemperatureConfort(20);
    zone.setTemperatureReduit(17);
    zone.setTemperatureHorsGel(8);
    zone.setTemperatureBoost(2);
}

Zone::Programmation programmeReduit() {
    Zone::Programmation programme;
    std::memset(&programme, 0, sizeof(programme));
    return programme;
}

void verifierStatutChaudiereConnect() {
    for (byte boiler : {0x80, 0x84}) {
        Banc banc;
        banc.config.useConnect(true);
        banc.config.boilerId(boiler);
        banc.connect.setIdAssociation(0xAC);
        initialiser(banc.z1, Zone::CONNECT);
        initialiser(banc.z2, Zone::CONNECT);
        initialiser(banc.z3, Zone::CONNECT);
        banc.chaudiere.begin();
        banc.chaudiere.publishMqtt();
        const char* topic = "frisquet/chaudiere/anomalieChaudiere";
        assert(publications.at(topic) == "None");
        auto collecter = [&](unsigned objectif, byte etat) {
            size_t traite = emissions.size();
            for (unsigned tour = 0; tour < 2000; ++tour) {
                banc.connect.pollReads();
                banc.connect.loop();
                if (emissions.size() > traite) {
                    const auto& tx = emissions.back();
                    assert(tx.size() == 10 && tx[0] == boiler && tx[1] == 0x7E && tx[5] == 3);
                    const uint16_t adresse = (tx[6] << 8) | tx[7];
                    const unsigned octets = 2 * ((tx[8] << 8) | tx[9]);
                    reception.assign(7 + octets, 0);
                    reception[0] = tx[1]; reception[1] = tx[0]; reception[2] = tx[2];
                    reception[3] = tx[3]; reception[4] = 0x81; reception[5] = 3; reception[6] = octets;
                    if (adresse == 0x7541) {reception[7] = boiler == 0x84 ? 0x36 : 0x19; reception[8] = 2; reception[10] = 0x11;}
                    if (adresse == 0xA02E) {assert(octets == 2); reception[7] = etat; reception[8] = 6;}
                    if (adresse == 0xA0FC) reception[8] = 8;
                    if (adresse == 0x7BA8 && octets == 40) {
                        // 0x7BA8 octet bas 0x21 (non décodé, pas publié) ; 0x7BA9 = 0x4CEA (pente 1,4) ; 0x7BAA : départ mini
                        // 20 / maxi 50 °C ; 0x7BAD octet haut 7 (autocontrôle 11:00) ; 0x7BB5 octet haut 10 (anti
                        // courts cycles, min) ; 0x7BB7 = 11, 0x7BB9 = 57 ; 0x7BB3 = 0x6200 (réchauffage ECS 64 min).
                        reception[8] = 0x21; reception[9] = 0x4C; reception[10] = 0xEA;
                        reception[7 + 2 * 5] = 0x07; reception[7 + 2 * 0x0D] = 0x0A;
                        reception[7 + 2 * 2] = 0x14; reception[8 + 2 * 2] = 0x32;
                        reception[8 + 2 * 0x0F] = 11; reception[8 + 2 * 0x11] = 57;
                        reception[7 + 2 * 0x0B] = 0x62;
                    }
                    if (adresse == 0x7B8C && octets == 56) reception[8 + 2 * 0x1B] = 0x6E; // 0x7BA7 ignoré
                    if (adresse == 0x7ABA && octets == 56) {
                        // Bloc Information de la PAC : consignes de départ Z1-Z3 (0x7ABD-0x7ABF) 22,5 / 27,0 / 24,5,
                        // départs Z1-Z3 (0x7AC6-0x7AC8) 24,0 / 26,0 / 25,0 °C, propres à chaque zone ; pression
                        // (0x7ACE) 0x1C00 = 1,40 bar.
                        const uint16_t zones[6] = {0x00E1, 0x010E, 0x00F5, 0x00F0, 0x0104, 0x00FA};
                        reception[7 + 2 * 0x14] = 0x1C;
                        reception[8 + 2 * 9] = 0x59; // 0x7AC3 : 8,9 °C
                        for (unsigned k = 0; k < 6; ++k) {
                            const unsigned i = k < 3 ? 3 + k : 12 + k - 3;
                            reception[7 + 2 * i] = zones[k] >> 8; reception[8 + 2 * i] = zones[k] & 0xFF;
                        }
                    }
                    if (adresse == 0x7B70 && octets == 56) {
                        // Bloc relevé sur une TEAMAO 4 SWELL, compresseur en marche (01/12/2026 10:47).
                        const uint16_t mots[28] = {0x0302, 0x0040, 0x0080, 0x0000, 0x03D2, 0x00EA, 0x04F6,
                            0x00E7, 0x00F6, 0x020D, 0x0000, 0x00E7, 0x00FA, 0x00D7, 0x00FF, 0x262A, 0x0501,
                            0x0005, 0x291E, 0x6120, 0, 0, 0, 0, 0, 0, 0x0002, 0x08CD};
                        for (unsigned k = 0; k < 28; ++k) {
                            reception[7 + 2 * k] = mots[k] >> 8; reception[8 + 2 * k] = mots[k] & 0xFF;
                        }
                    }
                    traite = emissions.size();
                }
                if (emissions.size() == objectif && reception.empty() && !banc.radio.busy()) return;
                tempsMs += 10;
            }
            assert(false && "collecte Connect non terminée");
        };
        // Collecte initiale : 7 lectures sur chaudière, 8 sur PAC (0x84 : sans consommations, avec ses 4 blocs).
        const unsigned initiales = boiler == 0x84 ? 8 : 7;
        collecter(initiales, 0x29);
        assert(banc.chaudiere.etatChaudiereConnu() && publications.at(topic) == "ON");
        if (boiler == 0x84) {
            bool compresseur = false;
            assert(banc.chaudiere.pac().etatCompresseur(compresseur) && compresseur);
            assert(banc.chaudiere.pac().temperatureTampon() == 24.6f);
            assert(publications.at("frisquet/pac/pacCompresseur") == "ON");
            assert(publications.at("frisquet/pac/pacCirculateur") == "ON");
            assert(publications.at("frisquet/pac/pacEcsEnCours") == "OFF");
            assert(publications.at("frisquet/pac/pacModeEcs") == "Stop");
            assert(publications.at("frisquet/pac/pacDebitCondenseur") == "978");
            // Le tampon et sa consigne sont communs à la PAC ; chaque zone garde son départ et sa consigne de
            // départ (bloc Information). Le ballon (0x7B79) donne la température ECS commune.
            assert(publications.at("frisquet/pac/pacTemperatureTampon") == "24.6");
            assert(publications.at("frisquet/pac/pacConsigneTampon") == "23.1");
            assert(publications.at("frisquet/pac/pacTemperatureSortieCondenseur") == "25.0"); // 0x7B7C = 0x00FA
            assert(banc.z1.getTemperatureDepart() == 24.0f && banc.z1.getTemperatureConsigneDepart() == 22.5f);
            assert(banc.z2.getTemperatureDepart() == 26.0f && banc.z2.getTemperatureConsigneDepart() == 27.0f);
            assert(banc.z3.getTemperatureDepart() == 25.0f && banc.z3.getTemperatureConsigneDepart() == 24.5f);
            assert(banc.chaudiere.getTemperatureECS() == 52.5f);
            assert(!publications.count("frisquet/pac/pacTemperatureBallonEcs"));
            assert(!publications.count("frisquet/pac/pacConsigneEauZ1"));
            // Extérieure lue dans le bloc Information : 8,9 °C, sans écrasement par 0x7BA7.
            assert(banc.chaudiere.getTemperatureExterieure() == 8.9f);
            assert(publications.at("frisquet/pac/pacFrequenceCompresseur") == "30");
            assert(publications.at("frisquet/pac/pacCourant") == "2");
            // Retour 0x7B7D = 21,5 ; puissance thermique = 978 L/h × 1,163 × (24,6 − 21,5) = 3526 W.
            assert(publications.at("frisquet/pac/pacTemperatureRetour") == "21.5");
            assert(publications.at("frisquet/pac/pacPuissanceThermique") == "3526");
            // 0x7BB7 = 11 dizaines de minutes de marche, 0x7BB9 = 57 minutes de production ECS.
            assert(publications.at("frisquet/pac/pacMarcheCompresseurJour") == "110");
            assert(publications.at("frisquet/pac/pacProductionEcsJour") == "57");
            // Valeurs du menu Info : 0x7BB3 = 0x6200 → 64 min ; 0x7B8B = 0x08CD → commande du débit 35 %.
            assert(publications.at("frisquet/pac/pacTempsRechauffageEcs") == "64");
            assert(publications.at("frisquet/pac/pacCommandeDebit") == "35");
            // Réglages lus dans la copie 0x7BA8 (décodés sur l'écran de la PAC le 03/12).
            assert(!publications.count("frisquet/pac/pacCommandeCirculateur"));
            assert(publications.at("frisquet/pac/pacPenteZ1") == "1.4");
            assert(publications.at("frisquet/pac/pacHeureAutocontrole") == "11:00");
            assert(publications.at("frisquet/pac/pacAntiCourtsCycles") == "10");
            assert(banc.chaudiere.pac().json().find("\"pacHeureAutocontrole\":\"11:00\"") != std::string::npos);
            const std::string json = banc.chaudiere.pac().json();
            assert(json.find("\"pacCompresseur\":true") != std::string::npos);
            assert(json.find("\"pacModeEcs\":\"Stop\"") != std::string::npos);
            assert(json.find("\"pacDebitCondenseur\":978") != std::string::npos);
            assert(json.find("\"pacTemperatureTampon\":24.6") != std::string::npos);
            assert(json.find("\"pacTemperatureSortieCondenseur\":25.0") != std::string::npos);
            assert(json.find("\"pacConsigneTampon\":23.1") != std::string::npos);
            assert(banc.chaudiere.estPac());
            // État 0x29 (fonctionnement) et compresseur en marche dans 0x7B70.
            assert(publications.at("frisquet/chaudiere/etatChaudiere") == "Chauffage");
            // A0FC lu avec un code inconnu de la PAC : le mode ECS vient du mode appliqué (0x7B73 = 00, Stop).
            assert(publications.at("frisquet/chaudiere/modeECS") == "Stop");
            // Production ECS chauffage arrêté (02/12/2026 22:14) : sortie eau chaude levée (0x7B71 = 0x0004) et
            // consigne de départ 0x7B7B = 65,0 °C au-dessus du départ maxi (50 °C) : seule l'eau chaude la demande.
            {
                const uint16_t mots[28] = {0x0302, 0x0004, 0x0080, 0x00E0, 0x023A, 0x00CD, 0x04F6, 0x00C6, 0x0183,
                    0x019A, 0x0000, 0x028A, 0x01D6, 0x0186, 0x01DB, 0x3D49, 0x0300, 0xFF04, 0x2B34, 0x5B38, 0, 0, 0,
                    0, 0, 0, 0x000A, 0x08CE};
                byte octets[56];
                for (unsigned k = 0; k < 28; ++k) {octets[2 * k] = mots[k] >> 8; octets[2 * k + 1] = mots[k] & 0xFF;}
                banc.chaudiere.pac().appliquer(0x7B70, octets, 28);
                assert(publications.at("frisquet/pac/pacEcsEnCours") == "ON");
                assert(banc.chaudiere.getNomEtatChaudiere() == "Production ECS");
                assert(banc.chaudiere.pac().json().find("\"pacEcsEnCours\":true") != std::string::npos);
                octets[3] = 0x00;   // sortie eau chaude retombée
                banc.chaudiere.pac().appliquer(0x7B70, octets, 28);
                assert(publications.at("frisquet/pac/pacEcsEnCours") == "ON");   // la consigne ECS seule suffit
                octets[23] = 0x32;  // consigne de départ 0x7B7B = 5,0 °C : plus d'eau chaude
                octets[22] = 0x00;
                banc.chaudiere.pac().appliquer(0x7B70, octets, 28);
                assert(publications.at("frisquet/pac/pacEcsEnCours") == "OFF");
            }
            // Chauffage, ballon sur Stop (04/12/2026 00:38) : octet haut de 0x7B70 = 0x0B (bit 3 levé), sortie eau
            // chaude à 0 et consigne de départ 44,4 °C : pas de production ECS.
            {
                const uint16_t mots[28] = {0x0B02, 0x0040, 0x0080, 0x0000, 0x03B4, 0x014F, 0x04F6, 0x01BC, 0x016B,
                    0x023A, 0x0000, 0x01BC, 0x0168, 0x014A, 0x016D, 0x3F43, 0x0101, 0xA805, 0x461A, 0x50CB, 0, 0, 0,
                    0, 0, 0, 0x0003, 0x084E};
                byte octets[56];
                for (unsigned k = 0; k < 28; ++k) {octets[2 * k] = mots[k] >> 8; octets[2 * k + 1] = mots[k] & 0xFF;}
                banc.chaudiere.pac().appliquer(0x7B70, octets, 28);
                assert(publications.at("frisquet/pac/pacEcsEnCours") == "OFF");
                assert(publications.at("frisquet/pac/pacCompresseur") == "ON");
            }
            // Le départ PAC (0x7B7C) reste distinct du tampon (0x7B78).
            assert(publications.at("frisquet/pac/pacTemperatureSortieCondenseur") == "36.0");
            assert(publications.at("frisquet/pac/pacTemperatureTampon") == "36.3");
            // Bloc Information (0x7ABA) : pression comme sur chaudière, sans grandeurs gaz.
            assert(publications.at("frisquet/chaudiere/pression") == "1.40");
            for (const auto& p : publications) {
                assert(p.first.find("frisquet/chaudiere/temperatureCDC") != 0);
                assert(p.first.find("frisquet/chaudiere/temperatureFumees") != 0);
                assert(p.first.find("frisquet/chaudiere/puissanceInstantanee") != 0);
                assert(p.first.find("frisquet/chaudiere/consommation") != 0);
            }
        } else {
            for (const auto& p : publications) assert(p.first.find("frisquet/pac/") != 0);
            assert(publications.at("frisquet/chaudiere/temperatureCDC") == "0.00");
            assert(publications.at("frisquet/chaudiere/puissanceInstantaneeChauffage") == "0.00");
        }
        setTime(0, 3, 0, 21, 11, 26);
        collecter(initiales + 2, 0x28);
        assert(publications.at(topic) == "OFF");

        Banc passif;
        passif.config.useConnect(true); passif.config.useConnectPassive(true);
        passif.config.boilerId(boiler); passif.connect.setIdAssociation(0xAC);
        passif.chaudiere.begin();
        passif.connect.loop(); passif.connect.pollReads();
        assert(emissions.empty() && !passif.radio.busy());
        Trame requete = {boiler, 0x7E, 0xAC, 0x51, 1, 3, 0xA0, 0x2E, 0, 1};
        reception = {0x7E, boiler, 0xAC, 0x51, 0x81, 3, 2, 0x29, 6};
        assert(passif.connect.onReceive(requete.data(), requete.size()));
        assert(publications.at(topic) == "ON" && emissions.empty());
    }
}

const char* const ENTITES_GAZ[] = {"temperatureCDC", "temperatureFumees", "puissanceInstantaneeECS",
    "puissanceInstantaneeChauffage", "consommationChauffage", "consommationECS", "consommationAnnuelleChauffage",
    "consommationAnnuelleECS"};

String configuration(const char* composant, const char* id) {
    return String("homeassistant/") + composant + "/openFrisio/" + id + "/config";
}

// Entités de la machine : noms, options ECS, entités gaz déclarées (chaudière) ou retirées (PAC).
void verifierEntitesMachine(bool pac) {
    for (const char* id : ENTITES_GAZ)
        assert(publications.at(configuration("sensor", id)).empty() == pac);
    // La pression d'eau est commune à la chaudière et à la PAC.
    assert(!publications.at(configuration("sensor", "pression")).empty());
    // Entités de la PAC : jamais déclarées sur chaudière, retirées si l'identifiant redevient 0x80.
    const auto tampon = publications.find(configuration("sensor", "pacTemperatureTampon"));
    assert(pac ? !tampon->second.empty() : tampon == publications.end() || tampon->second.empty());
    // Tampon et sa consigne déclarés ; anciennes entités en double retirées.
    if (pac) {
        assert(!publications.at(configuration("sensor", "pacTemperatureTampon")).empty());
        assert(!publications.at(configuration("sensor", "pacConsigneTampon")).empty());
        const auto depart = lireJson(publications.at(configuration("sensor", "pacTemperatureSortieCondenseur")));
        assert(depart["uniq_id"] == "openFrisio_pacTemperatureSortieCondenseur");
        assert(depart["name"] == "Température sortie condenseur");
        assert(depart["state_topic"] == "frisquet/pac/pacTemperatureSortieCondenseur");
        assert(depart["unit_of_measurement"] == "°C" && depart["device_class"] == "temperature");
        assert(depart["state_class"] == "measurement");
        assert(publications.at(configuration("sensor", "pacTemperatureBallonEcs")).empty());
        assert(publications.at(configuration("sensor", "pacConsigneEauZ1")).empty());
        assert(publications.at(configuration("sensor", "pacTemperatureDepart")).empty());
    }
    assert(lireJson(publications.at(configuration("sensor", "etatChaudiere")))["name"]
        == (pac ? "État PAC" : "État chaudière"));
    assert(lireJson(publications.at(configuration("binary_sensor", "anomalieChaudiere")))["name"]
        == (pac ? "Anomalie PAC" : "Anomalie chaudière"));
    const auto ecs = lireJson(publications.at(configuration("select", "modeECS")));
    assert(ecs["options"].size() == (pac ? 4U : 6U));
    if (pac) assert(ecs["options"][2] == "Eco+" && ecs["options"][3] == "Stop");
}

void verifierProfilPac() {
    {
        Banc banc;
        banc.config.useConnect(true); banc.config.useConnectPassive(true);
        banc.config.boilerId(0x84);
        banc.connect.setIdAssociation(0xAC);
        initialiser(banc.z1, Zone::CONNECT);
        initialiser(banc.z2, Zone::CONNECT);
        initialiser(banc.z3, Zone::CONNECT);
        banc.chaudiere.begin();
        verifierEntitesMachine(true);
        // Les variantes « Horaires » n'existent pas sur la PAC.
        assert(!banc.chaudiere.setModeECS(String("Eco Horaires")) && !banc.chaudiere.setModeECS(String("Eco+ Horaires")));
        assert(banc.chaudiere.setModeECS(String("Eco+")) && banc.chaudiere.getModeECS() == Chaudiere::ECOPLUS);

        auto mot = [](size_t i, uint16_t v) { reception[i] = v >> 8; reception[i + 1] = v & 0xFF; };
        auto lecturePac = [&](byte id, uint16_t adresse, byte octets, uint16_t dernierMot = 0, uint16_t mesure = 0) {
            Trame demande = {0x84, 0x7E, 0xAC, id, 1, 3, byte(adresse >> 8), byte(adresse), 0, 0x1C};
            reception = {0x7E, 0x84, 0xAC, id, 0x81, 3, octets};
            reception.resize(7 + octets, 0);
            if (octets == 56) mot(7 + 2 * 27, dernierMot);
            if (adresse == 0x7B70 && octets >= 26) {
                reception[7] = 0x03; // compresseur et circulateur
                mot(7 + 2 * (0x7B75 - 0x7B70), mesure);
                mot(7 + 2 * (0x7B7C - 0x7B70), 0xFFEB); // −2,1 °C
            }
            if (adresse == 0x7AA8) mot(7 + 2 * (0x7AB2 - 0x7AA8), mesure);
            return banc.connect.onReceive(demande.data(), demande.size());
        };
        assert(!lecturePac(0x53, 0x7B70, 40));
        auto& pac = banc.chaudiere.pac();
        bool compresseur = true;
        assert(!pac.etatCompresseur(compresseur) && isnan(pac.temperatureTampon()));
        assert(!publications.count("frisquet/pac/pacCompresseur"));
        assert(!publications.count("frisquet/pac/pacTemperatureSortieCondenseur"));
        // Les blocs étendus seuls alimentent les deux entités communes, sans émission radio.
        const auto txAvant = emissions.size();
        assert(lecturePac(0x4D, 0x7B70, 56, 0, 0x0159));
        assert(banc.z1.getTemperatureDepart() == 34.5f);
        assert(publications.at("frisquet/z1/temperatureDepart") == "34.50");
        assert(lecturePac(0x4E, 0x7B8C, 56, 0x005B));
        assert(banc.chaudiere.getTemperatureExterieure() == 9.1f);
        assert(publications.at("frisquet/sondeExterieure/temperatureExterieure") == "9.10");
        assert(lecturePac(0x4F, 0x7B8C, 56, 0x04F6));
        assert(banc.chaudiere.getTemperatureExterieure() == 9.1f);
        assert(isnan(banc.chaudiere.getPression()));
        assert(lecturePac(0x50, 0x7AA8, 56, 89, 0x1C00));
        assert(std::fabs(banc.chaudiere.getPression() - 1.4f) < 1e-4f);
        assert(lecturePac(0x5B, 0x7B8C, 56, 110));
        assert(banc.chaudiere.getTemperatureExterieure() == 8.9f);
        assert(emissions.size() == txAvant);

        const String sortieCondenseur = "frisquet/pac/pacTemperatureSortieCondenseur";
        const unsigned publicationsCondenseur = nombrePublications.at(sortieCondenseur);
        // Informations 2 passives (0x7AC4) : ballon ECS, départs et pression gardés, départ de la PAC à part, le
        // reste ignoré.
        Trame requete = {0x84, 0x7E, 0xAC, 0x51, 1, 3, 0x7A, 0xC4, 0, 0x1C};
        reception.assign(7 + 56, 0);
        const Trame entete = {0x7E, 0x84, 0xAC, 0x51, 0x81, 3, 56};
        std::copy(entete.begin(), entete.end(), reception.begin());
        mot(7, 525); mot(9, 315); mot(11, 235); mot(13, 0x04F6); mot(15, 0x04F6);
        mot(19, 900); mot(21, 20); mot(23, 30); mot(27, 0x1A00); mot(29, 0x4001);
        assert(banc.connect.onReceive(requete.data(), requete.size()));
        assert(banc.chaudiere.getTemperatureECS() == 52.5f && banc.z1.getTemperatureDepart() == 23.5f);
        assert(isnan(banc.chaudiere.getTemperatureCDC()) && isnan(banc.chaudiere.getTemperatureFumees()));
        assert(isnan(banc.chaudiere.getPuissanceInstantaneeECS()) && std::fabs(banc.chaudiere.getPression() - 1.3f) < 1e-4f);
        assert(banc.chaudiere.getModeFonctionnementRaw() == 0xFFFF);
        // Le bloc Information ne republie pas la sortie condenseur déjà reçue en 0x7B7C.
        assert(nombrePublications.at(sortieCondenseur) == publicationsCondenseur);
        assert(publications.at("frisquet/chaudiere/temperatureECS") == "52.50");
        assert(!publications.count("frisquet/chaudiere/pression") || publications.at("frisquet/chaudiere/pression") == "1.30");
        for (const char* id : ENTITES_GAZ) assert(!publications.count(String("frisquet/chaudiere/") + id));

        assert(lecturePac(0x58, 0x7B8C, 56, 110));
        assert(banc.chaudiere.getTemperatureExterieure() == 8.9f);
        assert(lecturePac(0x59, 0x7AA8, 56, 89));
        assert(banc.chaudiere.getTemperatureExterieure() == 8.9f);
        assert(lecturePac(0x5A, 0x7AA8, 56, 0x04F6));
        assert(banc.chaudiere.getTemperatureExterieure() == 8.9f);
        // La bonne taille est décodée.
        assert(lecturePac(0x54, 0x7B70, 56, 0, 0x0159));
        assert(banc.z1.getTemperatureDepart() == 23.5f);
        assert(publications.at("frisquet/pac/pacCompresseur") == "ON");
        assert(publications.at("frisquet/pac/pacTemperatureSortieCondenseur") == "-2.1");
        // Broker redémarré sans persistance : à la reconnexion, toutes les valeurs connues sont republiées,
        // même celles d'un autre bloc que celui reçu.
        courtierDisponible = false;
        assert(lecturePac(0x55, 0x7B70, 56));
        courtierDisponible = true;
        publications.clear();
        assert(lecturePac(0x56, 0x7B8C, 56));
        assert(publications.at("frisquet/pac/pacCompresseur") == "ON");
        assert(publications.at("frisquet/pac/pacTemperatureSortieCondenseur") == "-2.1");

        MqttManager::Options options;
        options.host = "broker";
        banc.mqtt.begin(options);
        courtierDisponible = false;
        banc.mqtt.loop(); // Reconnexion réussie, sans appliquer de bloc PAC hors ligne.
        courtierDisponible = true;
        publications.clear();
        assert(lecturePac(0x57, 0x7B8C, 56, 110));
        assert(publications.at("frisquet/pac/pacCompresseur") == "ON");
        assert(banc.chaudiere.getTemperatureExterieure() == 11.0f);

        // L'OLED et MQTT distinguent arrêt, absence de sonde et température négative.
        const byte etatArret[] = {0x02, 0x01};
        const byte sansSonde[] = {0x04, 0xF6};
        const byte tamponNegatif[] = {0xFF, 0xEC};
        pac.appliquer(0x7B70, etatArret, 1);
        pac.appliquer(0x7B78, sansSonde, 1);
        pac.appliquer(0x7B7C, sansSonde, 1);
        assert(publications.at("frisquet/pac/pacTemperatureSortieCondenseur") == "None");
        assert(pac.etatCompresseur(compresseur) && !compresseur);
        assert(isnan(pac.temperatureTampon()));
        assert(publications.at("frisquet/pac/pacCompresseur") == "OFF");
        assert(publications.at("frisquet/pac/pacTemperatureTampon") == "None");
        pac.appliquer(0x7B78, tamponNegatif, 1);
        assert(pac.temperatureTampon() == -2.0f);
        assert(publications.at("frisquet/pac/pacTemperatureTampon") == "-2.0");

        // Pas de consommation : 0x7AE0 contient autre chose, 0xA063 n'a pas de sens.
        requete = {0x84, 0x7E, 0xAC, 0x52, 1, 3, 0x7A, 0xE0, 0, 0x1C};
        reception = {0x7E, 0x84, 0xAC, 0x52, 0x81, 3, 56};
        reception.resize(7 + 56, 0x11);
        tempsMs = 7200000;
        setTime(12, 0, 0, 21, 11, 26);
        assert(!banc.connect.onReceive(requete.data(), requete.size()));
        requete = {0x84, 0x7E, 0xAC, 0x53, 1, 3, 0xA0, 0x63, 0, 0x18};
        reception = {0x7E, 0x84, 0xAC, 0x53, 0x81, 3, 48};
        reception.resize(7 + 48, 0x11);
        assert(!banc.connect.onReceive(requete.data(), requete.size()));
        assert(banc.chaudiere.getConsommationChauffage() == -1 && banc.chaudiere.getConsommationAnnuelleChauffage() == -1);
        assert(!banc.chaudiere.historiqueEnAttente() && !banc.connect.getConsommationsMensuelles().disponibles);
        banc.chaudiere.publishMqtt();
        for (const char* id : ENTITES_GAZ) assert(!publications.count(String("frisquet/chaudiere/") + id));
    }
    {
        // Identifiant appris après begin() (association, première réponse radio) : les entités suivent, à la
        // boucle principale seulement (appliquerProfil), jamais pendant la réception radio.
        Banc banc;
        banc.config.useConnect(true);
        banc.chaudiere.begin();
        verifierEntitesMachine(false);
        banc.chaudiere.setTemperatureCDC(60);
        banc.config.boilerId(0x84);
        assert(!banc.chaudiere.pac().active() && !publications.count(configuration("binary_sensor", "pacCompresseur")));
        banc.chaudiere.appliquerProfil();
        banc.chaudiere.publishMqtt();
        verifierEntitesMachine(true);
        assert(!publications.count("frisquet/chaudiere/temperatureCDC"));
        assert(banc.chaudiere.pac().active());
        banc.config.boilerId(0x80);
        banc.chaudiere.appliquerProfil();
        banc.chaudiere.publishMqtt();
        verifierEntitesMachine(false);
        assert(publications.at("frisquet/chaudiere/temperatureCDC") == "60.00");
        assert(!banc.chaudiere.pac().active() && banc.chaudiere.pac().json() == "{}");
    }
}

// PAC sans Connect (satellites seuls) : entités gaz retirées, mais aucune entité PAC, qui resterait inconnue.
void verifierPacSansConnect() {
    Banc banc;
    banc.config.useSatelliteZ1(true);
    banc.config.boilerId(0x84);
    banc.chaudiere.begin();
    banc.chaudiere.appliquerProfil();
    for (const char* id : ENTITES_GAZ) assert(publications.at(configuration("sensor", id)).empty());
    assert(!banc.chaudiere.pac().active());
    for (const auto& p : publications) assert(p.first.find("/pac") == std::string::npos);
}

bool pacVueEnregistree() {
    Config relue;
    relue.load();
    return relue.pacVue();
}

// Identifiant revenu à 0x80 pendant une coupure MQTT, puis redémarrage : les entités de la PAC vues avant
// sont retirées une fois le broker joint, une seule fois ; une chaudière jamais vue en PAC ne retire rien.
void verifierRetraitPacApresRedemarrage() {
    {
        Banc banc;
        banc.config.load();
        banc.config.useConnect(true);
        banc.config.boilerId(0x84);
        banc.chaudiere.begin();
        assert(banc.chaudiere.pac().active() && pacVueEnregistree());
    }
    for (bool vue : {true, false}) {
        Banc banc;
        banc.config.load();
        banc.config.useConnect(true);
        banc.config.boilerId(0x80);
        banc.config.pacVue(vue);
        banc.config.save();
        courtierDisponible = false;
        banc.chaudiere.begin();
        banc.chaudiere.appliquerProfil();
        assert(pacVueEnregistree() == vue);
        courtierDisponible = true;
        publications.clear();
        banc.chaudiere.appliquerProfil();
        const String compresseur = configuration("binary_sensor", "pacCompresseur");
        if (vue) {
            assert(publications.at(compresseur).empty());
            assert(publications.at(configuration("sensor", "pacTemperatureTampon")).empty());
            assert(publications.at(configuration("sensor", "pacTemperatureBallonEcs")).empty());
        }
        for (const auto& p : publications) assert(vue == (p.first.find("/pac") != std::string::npos));
        assert(!pacVueEnregistree() && !banc.config.pacVue());
        publications.clear();
        banc.chaudiere.appliquerProfil();
        assert(publications.empty());
    }
}

// Connect actif sur PAC : le mode ECS suit le mode appliqué (0x7B73), y compris un changement fait sur la
// façade, sauf dans les 10 minutes qui suivent un envoi du module.
void verifierModeEcsPacActif(bool formatGaz) {
    Banc banc;
    banc.config.useConnect(true);
    banc.config.boilerId(0x84);
    banc.connect.setIdAssociation(0xAC);
    initialiser(banc.z1, Zone::CONNECT);
    initialiser(banc.z2, Zone::CONNECT);
    initialiser(banc.z3, Zone::CONNECT);
    banc.chaudiere.begin();
    // Horloge à x4:00 : hors de la fenêtre de silence et des autres créneaux.
    setTime(0, 4, 0, 21, 11, 26);
    // Répondre aux lectures du module jusqu'à `objectif` émissions ; `mode` = octet bas de 0x7B73.
    auto lire = [&](size_t objectif, byte mode) {
        size_t traite = emissions.size();
        for (unsigned tour = 0; tour < 2000; ++tour) {
            banc.connect.pollReads();
            banc.connect.loop();
            if (emissions.size() > traite) {
                const auto& tx = emissions.back();
                assert(tx.size() == 10 && tx[5] == 3);
                const uint16_t adresse = (tx[6] << 8) | tx[7];
                const unsigned octets = 2 * ((tx[8] << 8) | tx[9]);
                reception.assign(7 + octets, 0);
                reception[0] = tx[1]; reception[1] = tx[0]; reception[2] = tx[2];
                reception[3] = tx[3]; reception[4] = 0x81; reception[5] = 3; reception[6] = octets;
                if (adresse == 0x7541) {
                    reception[7] = formatGaz ? 0x30 : 0x36;
                    reception[8] = formatGaz ? 0 : 5;
                    reception[10] = formatGaz ? 0x15 : 0x11;
                }
                if (adresse == 0xA0FC && formatGaz) reception[8] = 0xA8;
                if (adresse == 0x7ABA && formatGaz) reception[8 + 2 * 11] = 0xF3; // 0x7AC5 : 24,3 °C
                if (adresse == 0x7B70) reception[7 + 2 * 3 + 1] = mode;
                traite = emissions.size();
            }
            if (emissions.size() == objectif && reception.empty() && !banc.radio.busy()) return;
            tempsMs += 10;
        }
        assert(false && "lectures PAC non terminées");
    };
    lire(formatGaz ? 5 : 8, 0x00);
    assert(banc.chaudiere.getModeECS() == Chaudiere::STOP);
    if (formatGaz) {
        banc.chaudiere.appliquerProfil();
        assert(publications.at(configuration("binary_sensor", "pacCompresseur")).empty());
        assert(publications.at(configuration("sensor", "pacConsigneTampon")).empty());
        assert(publications.at(configuration("sensor", "pacTemperatureSortieCondenseur")).empty());
        assert(publications.at(configuration("sensor", "pacModeEcs")).empty());
        assert(!publications.at(configuration("select", "modeECS")).empty());
        assert(!publications.at(configuration("sensor", "pacTemperatureTampon")).empty());
        assert(!publications.at(configuration("binary_sensor", "pacDemandeChauffeZ1")).empty());
        for (const auto& entree : banc.appareil.entities) {
            if (entree.first.compare(0, 3, "pac") == 0)
                assert(entree.first == "pacTemperatureTampon" || entree.first == "pacDemandeChauffeZ1");
        }
        assert(banc.chaudiere.pac().temperatureTampon() == 24.3f);
        assert(publications.at("frisquet/pac/pacTemperatureTampon") == "24.3");
        assert(banc.chaudiere.pac().json().find("\"pacTemperatureTampon\":24.3") != std::string::npos);
        assert(isnan(banc.chaudiere.getTemperatureCDC()));
        const char* modes[] = {"Eco", "Eco+", "Max", "Stop"};
        const byte valeurs[] = {0x88, 0x98, 0x80, 0xA8};
        for (byte i = 0; i < 4; ++i) {
            banc.connect.setIdMessage(0x40 + i);
            reception = {0x7E, 0x84, 0xAC, byte(0x41 + i), 0x81, FrisquetRadio::INIT, 2, 0, valeurs[i]};
            banc.connect.handleModeEcsCommand(modes[i]);
            assert(emissions.size() == 6U + i && emissions.back()[7] == 0xFC);
            assert(emissions.back().back() == valeurs[i]);
            assert(publications.at("frisquet/chaudiere/modeECS") == modes[i]);
        }
        return;
    }
    // Mode connu, puis changé sur la façade : repris à la lecture suivante de l'état.
    banc.chaudiere.setModeECS(Chaudiere::ECO);
    tempsMs += 150000;
    lire(10, 0x00);
    assert(banc.chaudiere.getModeECS() == Chaudiere::STOP);
    assert(publications.at("frisquet/chaudiere/modeECS") == "Stop");
    // Envoi réussi de Max : la PAC accuse l'écriture de 0xA0FC.
    banc.connect.setIdMessage(0x40);
    reception = {0x7E, 0x84, 0xAC, 0x41, 0x81, FrisquetRadio::INIT, 2, 0, 0xB9};
    banc.connect.handleModeEcsCommand("Max");
    assert(emissions.size() == 11 && emissions.back()[7] == 0xFC && emissions.back().back() == 0xB9);
    assert(banc.chaudiere.getModeECS() == Chaudiere::MAX && publications.at("frisquet/chaudiere/modeECS") == "Max");
    const uint32_t envoi = tempsMs;
    // La PAC applique encore Stop pendant quelques minutes : la commande n'est pas contredite.
    size_t lectures = 11;
    while (tempsMs - envoi < 600000 - 150000) {
        tempsMs += 150000;
        lire(lectures += 2, 0x00);
        assert(banc.chaudiere.getModeECS() == Chaudiere::MAX);
    }
    // Dix minutes après l'envoi, le mode appliqué fait foi (ici : Eco, choisi sur la façade).
    tempsMs = envoi + 600000;
    lire(lectures + 2, 0x60);
    assert(banc.chaudiere.getModeECS() == Chaudiere::ECO);
    assert(publications.at("frisquet/chaudiere/modeECS") == "Eco");
}

void verifierTamponPac30Passif() {
    Banc banc;
    banc.config.useConnect(true);
    banc.config.useConnectPassive(true);
    banc.config.boilerId(0x84);
    banc.connect.setIdAssociation(0xAC);
    banc.z1.setSource(Zone::SOURCE::CONNECT);
    banc.z1.begin();
    banc.chaudiere.begin();
    const String compresseur = configuration("binary_sensor", "pacCompresseur");
    const String energie = configuration("sensor", "pacElectriciteChauffageJour");
    assert(!publications.at(compresseur).empty() && !publications.at(energie).empty());
    Trame version = {0x84, 0x7E, 0xAC, 0x51, 1, 3, 0x75, 0x41, 0, 2};
    reception = {0x7E, 0x84, 0xAC, 0x51, 0x81, 3, 4, 0x30, 0, 0, 0x15};
    assert(banc.connect.onReceive(version.data(), version.size()));
    banc.chaudiere.appliquerProfil();
    assert(!banc.appareil.entities.count("pacCompresseur") && !banc.appareil.entities.count("pacElectriciteChauffageJour"));
    assert(publications.at(compresseur).empty() && publications.at(energie).empty());
    auto information2 = [&](byte id, uint16_t tampon, uint16_t ballon = 525) {
        Trame requete = {0x84, 0x7E, 0xAC, id, 1, 3, 0x7A, 0xC4, 0, 0x1C};
        reception = {0x7E, 0x84, 0xAC, id, 0x81, 3, 56, byte(ballon >> 8), byte(ballon),
                     byte(tampon >> 8), byte(tampon), 0x01, 0x86}; // Départ Z1 : 39 °C.
        reception.resize(63, 0);
        assert(banc.connect.onReceive(requete.data(), requete.size()));
    };
    information2(0x52, 0x00F3);
    assert(banc.chaudiere.pac().temperatureTampon() == 24.3f);
    assert(publications.at("frisquet/z1/temperatureDepart") == "39.00");
    assert(!banc.appareil.entities.count("temperatureDepartZ2"));
    assert(!banc.appareil.entities.count("temperatureDepartZ3"));
    const String ecs = "frisquet/chaudiere/temperatureECS";
    assert(publications.at(ecs) == "52.50");
    information2(0x55, 0x00F3, 0x270F);
    assert(isnan(banc.chaudiere.getTemperatureECS()));
    assert(publications.at(ecs) == "None" && publications.at(ecs + "/availability") == "offline");
    information2(0x56, 0x00F3, 0x04F6);
    assert(isnan(banc.chaudiere.getTemperatureECS()));
    assert(publications.at(ecs) == "None");
    information2(0x53, 0x04F6);
    assert(isnan(banc.chaudiere.pac().temperatureTampon()));
    assert(publications.at("frisquet/pac/pacTemperatureTampon") == "None");
    assert(banc.chaudiere.pac().json().find("\"pacTemperatureTampon\":null") != std::string::npos);
    assert(publications.at(ecs) == "52.50" && publications.at(ecs + "/availability") == "online");
    version[3] = 0x54;
    reception = {0x7E, 0x84, 0xAC, 0x54, 0x81, 3, 4, 0x36, 5, 0, 0x11};
    assert(banc.connect.onReceive(version.data(), version.size()));
    banc.chaudiere.appliquerProfil();
    assert(!publications.at(compresseur).empty() && !publications.at(energie).empty());
    assert(emissions.empty());
}

void verifierCreneaux() {
    byte semaine[42] = {};
    semaine[0] = 1;
    semaine[41] = 128;
    assert(ZoneProgram::comfort(semaine, 0));
    assert(!ZoneProgram::comfort(semaine, 1));
    assert(ZoneProgram::comfort(semaine, 335));
    assert(ZoneProgram::comfort(semaine, 336));
    assert(ZoneProgram::nextTransition(semaine, 335, 120) == 3480);
    std::memset(semaine, 0, sizeof(semaine));
    assert(ZoneProgram::nextTransition(semaine, 0, 0) == 0);
    std::memset(semaine, 255, sizeof(semaine));
    assert(ZoneProgram::nextTransition(semaine, 335, 1799) == 0);
    for (unsigned i = 0; i < 336; ++i) {
        std::memset(semaine, 0, sizeof(semaine));
        semaine[i / 8] = 1U << (i % 8);
        assert(ZoneProgram::comfort(semaine, i));
        assert(ZoneProgram::nextTransition(semaine, i, 1799) == 1);
    }
}

void verifierOptions() {
    Banc banc;
    Zone& z = banc.z1;
    for (byte options : {0x20, 0x21, 0x24, 0x25, 0x27}) {
        z.setModeOptions(options);
        z.setMode(Zone::CONFORT);
        assert(z.getModeOptions() == 0x01);
        z.setModeOptions(options);
        z.setMode(Zone::REDUIT);
        assert(z.getModeOptions() == 0x00);
        z.setModeOptions(options);
        z.setMode(Zone::HORS_GEL);
        assert(z.getModeOptions() == 0x10);
    }
    z.setModeOptions(0xED);
    z.setMode(Zone::CONFORT);
    assert(z.getModeOptions() == 0xC9);
    z.setModeOptions(0x25);
    z.setMode(Zone::AUTO, true);
    assert(z.getModeOptions() == 0x25);

    z.setMode(Zone::CONFORT);
    z.activerBoost();
    const byte options = z.getModeOptions();
    for (byte invalide : {0x09, 0x00}) {
        z.setMode(static_cast<Zone::MODE_ZONE>(invalide));
        assert(z.getMode() == Zone::CONFORT && z.getModeOptions() == options);
        assert(z.boostActif());
    }
    z.setMode(Zone::REDUIT);
    assert(z.getMode() == Zone::REDUIT && z.boostActif());
    z.setMode(Zone::INCONNU);
    assert(z.getMode() == Zone::INCONNU);
}

void verifierModesLocaux() {
    Banc banc;
    Zone& z = banc.z1;
    z.setSource(Zone::SATELLITE_VIRTUEL);
    z.setPilotageActif(true);
    assert(!z.appliquerPreset("Confort permanent") && z.getMode() == Zone::INCONNU);
    initialiser(z, Zone::SATELLITE_VIRTUEL);
    auto climat = lireJson(publications.at(decouverte));
    assert(climat["preset_modes"].is<JsonArray>());
    unsigned dureesBoost = 0;
    for (auto mode : climat["preset_modes"].as<JsonArray>()) {
        const auto nom = mode.as<const char*>();
        assert(!strstr(nom, "Dérogation") && strcmp(nom, "Boost") != 0);
        if (strncmp(nom, "Boost ", 6) == 0) ++dureesBoost;
    }
    assert(dureesBoost == 4);
    assert(climat["preset_mode_value_template"] == "{{ 'None' if value == 'Boost' else value }}");
    assert(climat["mode_command_topic"] == "frisquet/z1/thermostat/set");
    const auto nombre = nombrePublications.at(decouverte);
    z.loop();
    assert(nombrePublications.at(decouverte) == nombre);
    assert(!z.appliquerPreset("Auto") && !z.appliquerPreset("Dérogation Confort"));
    assert(z.appliquerPreset("Confort permanent") && z.getMode() == Zone::CONFORT);
    assert(z.getNomMode() == "Confort" && z.getTemperatureConsigne() == 20);
    assert(publications.at("frisquet/z1/thermostat") == "heat");
    assert(z.appliquerPreset("Réduit") && z.getNomMode() == "Réduit");
    assert(z.getTemperatureConsigne() == 17 && publications.at("frisquet/z1/regime") == "Réduit");
    assert(z.appliquerPreset("Hors Gel") && z.getTemperatureConsigne() == 8);
    assert(z.appliquerPreset("Boost") && z.getNomMode() == "Boost");
    assert(z.getTemperatureConsigne() == 22 && publications.at("frisquet/z1/mode") == "Boost 1 h");
    for (byte confort : {30, 28, 30}) {
        z.setTemperatureConfort(confort);
        assert(z.appliquerPreset("Boost") && z.getTemperatureConsigne() == 30);
        z.setTemperatureBoost(5);
    }
    z.setTemperatureConfort(20);
    z.setTemperatureBoost(2);
    assert(z.appliquerConsigne(23) && z.getTemperatureConsigne() == 23 && z.getTemperatureConfort() == 21);
    assert(!z.appliquerConsigne(NAN) && !z.appliquerConsigne(31) && !z.appliquerConsigne(5));
    assert(z.appliquerPreset("none") && !z.boostActif() && z.getMode() == Zone::CONFORT);
    assert(z.appliquerPreset("Boost"));
    const auto ecritures = Preferences::ecritures;
    assert(!z.appliquerPreset("invalide") && Preferences::ecritures == ecritures);
    z.setPilotageActif(false);
    assert(!z.appliquerPreset("Réduit") && z.boostActif() && !z.appliquerConsigne(19));
    climat = lireJson(publications.at(decouverte));
    for (const char* cle : {"mode_command_topic", "temperature_command_topic", "preset_mode_command_topic",
                            "preset_modes", "preset_mode_state_topic"})
        assert(climat[cle].isNull());
}

void verifierBoostTemporise() {
    Banc banc;
    banc.mqtt.begin(MqttManager::Options{});
    Zone& z = banc.z1;
    initialiser(z, Zone::SATELLITE_VIRTUEL);
    struct Preset { const char* nom; uint32_t minutes; };
    for (Preset preset : {Preset{"Boost 30 min", 30}, {"Boost 1 h", 60}, {"Boost 2 h", 120}, {"Boost 3 h", 180}}) {
        assert(z.appliquerPreset(preset.nom));
        assert(publications.at("frisquet/z1/mode") == preset.nom);
        tempsMs += preset.minutes * 60000 - 1;
        z.loop();
        assert(z.boostActif());
        ++tempsMs;
        z.loop();
        assert(!z.boostActif() && z.getMode() == Zone::CONFORT && z.getTemperatureConsigne() == 20);
    }
    // Le switch MQTT conserve son interface historique et applique une heure.
    char boostTopic[] = "frisquet/z1/boost/set";
    byte on[] = {'O', 'N'};
    receptionMqtt(boostTopic, on, sizeof(on));
    assert(z.boostActif());
    tempsMs += 3599999;
    z.loop();
    assert(z.boostActif());
    ++tempsMs;
    z.loop();
    assert(!z.boostActif());

    setTime(12, 0, 0, 25, 10, 26);
    assert(z.appliquerPreset("Boost 30 min"));
    Zone restauree(ID_ZONE_1, banc.mqtt);
    restauree.setSource(Zone::SATELLITE_VIRTUEL);
    restauree.setPilotageActif(true);
    restauree.begin();
    heureChaudiere += 1799;
    restauree.loop();
    assert(restauree.boostActif());
    ++heureChaudiere;
    restauree.loop();
    assert(!restauree.boostActif());

    // Avec Connect, l'expiration remplace un ordre Boost encore en attente.
    initialiser(banc.z2, Zone::CONNECT);
    assert(banc.z2.appliquerPreset("Boost 30 min"));
    assert(banc.z2.enAttente() && (banc.z2.demande().options & 0x40));
    tempsMs += 1800000;
    banc.z2.loop();
    assert(banc.z2.enAttente() && !(banc.z2.demande().options & 0x40));
}

void verifierDerogationApresRedemarrage() {
    Banc banc;
    Zone& z = banc.z1;
    initialiser(z, Zone::SATELLITE_VIRTUEL);
    auto programme = programmeReduit();
    programme.dimanche[0] = 0x0C; // Confort de 01 h à 02 h.
    z.modifierProgrammation(programme);
    assert(!z.programmationEnvoiEnAttente());
    setTime(0, 15, 0, 25, 10, 26); // Dimanche 25 octobre 2026
    assert(z.appliquerPreset("Auto") && !z.confortActif() && !z.boostActif());
    assert(publications.at("frisquet/z1/thermostat") == "auto");
    assert(z.appliquerPreset("Dérogation Confort") && z.derogationActive() && z.confortActif());
    assert(publications.at("frisquet/z1/mode") == "Dérogation Confort");
    const auto climat = lireJson(publications.at(decouverte));
    bool proposee = false;
    for (auto mode : climat["preset_modes"].as<JsonArrayConst>())
        if (mode == "Dérogation Confort") proposee = true;
    assert(proposee);
    heureChaudiere += 15 * 60;
    z.loop();
    assert(z.derogationActive());

    Zone restauree(ID_ZONE_1, banc.mqtt);
    restauree.setSource(Zone::SATELLITE_VIRTUEL);
    restauree.begin();
    restauree.setPilotageActif(true);
    heureChaudiere += 30 * 60 - 1;
    restauree.loop();
    assert(restauree.derogationActive());
    ++heureChaudiere;
    restauree.loop();
    assert(!restauree.derogationActive() && restauree.confortActif());
    assert(restauree.appliquerPreset("Dérogation Réduit") && !restauree.confortActif());
    assert(restauree.getTemperatureConsigne() == 17);
    assert(restauree.appliquerPreset("Auto") && !restauree.derogationActive() && restauree.confortActif());
    heureChaudiere += 3600;
    restauree.loop();
    assert(restauree.reduitActif() && restauree.getTemperatureConsigne() == 17);
    assert(restauree.appliquerPreset("Dérogation Confort"));
    heureConnue = false;
    heureChaudiere += 7200;
    restauree.loop();
    assert(restauree.derogationActive() && !restauree.appliquerPreset("Auto"));
    heureConnue = true;
    restauree.loop();
    restauree.setProgrammation(programmeReduit(), true);
    assert(restauree.appliquerPreset("Auto") && !restauree.appliquerPreset("Dérogation Confort"));
}

Trame statut(byte zone = ID_ZONE_1) {
    // Statut A029 du 20 novembre. L’adresse d’écriture dépend de la zone.
    return {0x80,zone,0x12,0x14,0x01,0x17,0xA0,0x29,0x00,0x15,0xA0,
            static_cast<byte>(0x2F + 5 * (zone - ID_ZONE_1)),0x00,0x04,0x08,0x00,0xC9,0x00,0xBE,0x00,0x21,0x02,0x28};
}

void observer(Banc& banc, const Trame& trame) {
    banc.connect.observerSatellite(trame.data(), trame.size());
}

void avancer(Banc& banc, uint32_t depuisStatut) {
    heureChaudiere += depuisStatut / 1000 - (tempsMs - banc.origine) / 1000;
    tempsMs = banc.origine + depuisStatut;
    banc.z1.actualiserLivraison();
    banc.z2.actualiserLivraison();
    banc.z3.actualiserLivraison();
    banc.connect.envoiZones();
}

void preparerConnect(Banc& banc) {
    RadioSchedule::resetClockSync();
    banc.config.useConnect(true);
    banc.config.useSatelliteZ1(true);
    banc.connect.setIdAssociation(0xac);
    initialiser(banc.z1, Zone::CONNECT);
    banc.z1.setMode(Zone::CONFORT);
    banc.z1.confirmerMode();
    banc.z1.setTemperatureConsigne(20);
    banc.z1.setProgrammation(programmeReduit(), true);
    banc.origine = tempsMs;
    const byte dateInitiale[6] = {0x26, 0x10, 0x25, 0x00, 0x00, 0x12};
    assert(banc.connect.setDateRecue(dateInitiale));
    observer(banc, statut());
}

Trame envoyerEtPreparerAccuse(Banc& banc, byte sequenceCapture = 0) {
    const size_t avant = emissions.size();
    for(unsigned i = 0; i < 1800 && emissions.size() == avant; ++i)
        avancer(banc, tempsMs - banc.origine + 100);
    assert(emissions.size() == avant + 1);
    const Trame& tx = emissions.back();
    const byte sequence = sequenceCapture ? sequenceCapture : static_cast<byte>(avant + 1);
    const Trame entete = {0x80, 0x7e, banc.connect.getIdAssociation(), sequence, 8, 0x17};
    assert(tx.size() == 63 && std::equal(entete.begin(), entete.end(), tx.begin()));
    Trame accuse = {0x7e, 0x80, banc.connect.getIdAssociation(), sequence, 0x88, 0x17};
    accuse.insert(accuse.end(), tx.begin() + 14, tx.end());
    return accuse;
}

void verifierAccuses() {
    Banc banc;
    preparerConnect(banc);
    Zone& z = banc.z1;
    for (const char* preset : {"Réduit", "Auto", "Dérogation Confort", "Boost", "Hors Gel", "Confort"}) {
        const auto precedent = z.getMode();
        assert(z.appliquerPreset(preset) && z.enAttente() && z.getMode() == precedent);
        auto accuse = envoyerEtPreparerAccuse(banc);
        assert(banc.connect.onReceive(accuse.data(), accuse.size()));
        assert(!z.enAttente() && publications.at("frisquet/z1/mode") == (String(preset) == "Boost" ? "Boost 1 h" : preset));
    }
    assert(z.appliquerConsigne(21) && z.getTemperatureConsigne() == 20);
    auto accuse = envoyerEtPreparerAccuse(banc);
    auto relais = accuse;
    relais[0] = 8;
    relais[4] = 0x7e;
    assert(!banc.connect.onReceive(relais.data(), relais.size()));
    assert(!banc.connect.onReceive(accuse.data(), accuse.size() - 1));
    auto errone = accuse;
    ++errone[7]; // Température confort
    assert(!banc.connect.onReceive(errone.data(), errone.size()));
    errone = accuse;
    ++errone[3]; // Identifiant d'une commande jamais envoyée
    assert(!banc.connect.onReceive(errone.data(), errone.size()));

    assert(z.appliquerConsigne(22));
    assert(!banc.connect.onReceive(accuse.data(), accuse.size()));
    assert(z.getTemperatureConfort() == 20 && z.demande().confort == 22);
    auto premierAccuse = envoyerEtPreparerAccuse(banc);
    envoyerEtPreparerAccuse(banc);
    assert(banc.connect.onReceive(premierAccuse.data(), premierAccuse.size()));
    assert(z.getTemperatureConfort() == 22 && z.getTemperatureConsigne() == 22);
}

Trame lireTrame(std::istream& capture) {
    std::string ligne;
    assert(std::getline(capture, ligne));
    std::istringstream octets(ligne);
    Trame trame;
    unsigned valeur;
    while (octets >> std::hex >> valeur) {
        assert(valeur <= 255);
        trame.push_back(static_cast<byte>(valeur));
    }
    assert(octets.eof());
    return trame;
}

void verifierCaptures(const char* chemin) {
    // Passerelle Z1, le 18 novembre 2026 ; accusés à 10:57:01 et 11:07:00
    // sur l’horloge chaudière. Le premier thermostat était déjà en Auto.
    std::ifstream capture(chemin);
    for (bool automatique : {true, false}) {
        const auto tx = lireTrame(capture);
        auto accuse = lireTrame(capture);
        assert(tx.size() == 63 && accuse.size() == 55);
        Banc banc;
        preparerConnect(banc);
        banc.connect.setIdAssociation(0x5f);
        auto& z = banc.z1;
        Zone::Programmation programme;
        std::memcpy(&programme, tx.data() + 21, sizeof(programme));
        z.setProgrammation(programme, true);
        z.setTemperatureReduit(15);
        z.setTemperatureHorsGel(12);
        z.setMode(automatique ? Zone::AUTO : Zone::CONFORT);
        z.setModeOptions(automatique ? 0x25 : 0x01);
        assert(z.appliquerConsigne(automatique ? 19.5f : 19.0f));
        banc.connect.setIdMessage(tx[3] - 1);
        envoyerEtPreparerAccuse(banc, tx[3]);
        assert(!emissions.empty() && emissions.back() == tx);
        assert(banc.connect.onReceive(accuse.data(), accuse.size()));
        assert(!z.enAttente() && z.getTemperatureConsigne() == (automatique ? 19.5f : 19.0f));
    }
}

void verifierRelectures() {
    for (bool physique : {false, true}) {
        Banc banc;
        preparerConnect(banc);
        Satellite satellite(banc.radio, banc.config, banc.mqtt, banc.z1, banc.chaudiere);
        satellite.setIdAssociation(0x62);
        auto& z = banc.z1;
        assert(z.appliquerConsigne(21));
        envoyerEtPreparerAccuse(banc);
        auto ecriture = emissions.back();
        ecriture[0] = physique ? 0x80 : 0x7e;
        ecriture[1] = physique ? 8 : 0x80;
        ecriture[2] = physique ? 0x62 : 0xac;
        ecriture[4] = physique ? 1 : 8;
        auto recevoir = [&]() {
            return physique ? satellite.onReceive(ecriture.data(), ecriture.size())
                            : banc.connect.onReceive(ecriture.data(), ecriture.size());
        };
        ecriture[2] ^= 1;
        recevoir();
        assert(z.enAttente());
        ecriture[2] ^= 1;
        --ecriture[15];
        recevoir();
        assert(z.enAttente());
        ++ecriture[15];
        assert(recevoir() && !z.enAttente() && z.getTemperatureConsigne() == 21);
    }
}

void verifierConsignePendantObservation() {
    Banc banc;
    preparerConnect(banc);
    Satellite satellite(banc.radio, banc.config, banc.mqtt, banc.z1, banc.chaudiere);
    satellite.begin(false);
    Trame demande = {0x80,0x08,0xB0,0x10,0x01,0x17,0xA0,0x33,0x00,0x01,
                     0xA0,0x2F,0x00,0x04,0x08,0x00,0xE1,0x00,0xD7,0x00,0x01,0x00,0xD2};
    assert(satellite.onReceive(demande.data(), demande.size()));
    assert(banc.z1.appliquerConsigne(23.5f));
    reception = {0x08,0x80,0xB0,0x10,0x81,0x17,0x02,0x00,0xC6};
    tempsMs += 300;
    banc.radio.pollObservation();
    satellite.pollObservation();
    assert(banc.z1.getTemperatureConsigne() == 21.5f);
    assert(banc.z1.enAttente() && banc.z1.demande().consigne == 23.5f);
}

void verifierAttenteProgramme() {
    Banc banc;
    initialiser(banc.z1, Zone::CONNECT);
    banc.connect.setIdAssociation(0xac);
    banc.config.useSatelliteZ1(true);
    banc.z1.setMode(Zone::CONFORT);
    assert(banc.z1.appliquerConsigne(21));
    const String motif = "[CONNECT] Zone 1 en attente d'une programmation connue (radio ou mémoire).";
    banc.origine = tempsMs;
    setTime(0, 0, 14, 25, 10, 26);
    observer(banc, statut());
    for (unsigned i = 0; i < 5; ++i) avancer(banc, 120000 + i);
    assert(emissions.empty() && std::count(journal.begin(), journal.end(), motif) == 1);
    banc.z1.setProgrammation(programmeReduit(), true);
    banc.connect.envoiZones();
    assert(emissions.size() == 1);
}

void verifierRepriseConnect() {
    Banc banc;
    banc.mqtt.begin(MqttManager::Options{});
    preparerConnect(banc);
    assert(banc.z1.appliquerConsigne(21));
    Zone restauree(ID_ZONE_1, banc.mqtt);
    restauree.setSource(Zone::CONNECT);
    restauree.setPilotageActif(true);
    restauree.begin();
    assert(restauree.nonConfirmee() && !restauree.enAttente());
    assert(restauree.getTemperatureConsigne() == 20 && restauree.demande().consigne == 21);
    const auto bouton = lireJson(publications.at("homeassistant/button/openFrisio/reessayerCommandeZ1/config"));
    assert(bouton["availability_mode"] == "all");
    assert(bouton["availability"][0]["topic"] == banc.appareil.availabilityTopic.full);
    assert(bouton["availability"][1]["topic"] == "frisquet/z1/commande");
    assert(strstr(bouton["availability"][1]["value_template"].as<const char*>(), "Modification non confirmée"));

    const auto capteur = lireJson(publications.at("homeassistant/sensor/openFrisio/suiviCommandeZ1/config"));
    assert(capteur["state_topic"] == "frisquet/z1/commande");
    assert(capteur["json_attributes_topic"] == "frisquet/z1/commande");
    restauree.publishMqtt();
    auto suivi = lireJson(publications.at("frisquet/z1/commande"));
    assert(suivi["etat"] == "Modification non confirmée");
    assert(suivi["valeur_confirmee"] == 20 && suivi["valeur_demandee"] == 21);

    char sujet[] = "frisquet/z1/commande/reessayer";
    byte pression[] = {'P', 'R', 'E', 'S', 'S'};
    assert(bouton["command_topic"] == sujet);
    receptionMqtt(sujet, pression, sizeof(pression));
    suivi = lireJson(publications.at("frisquet/z1/commande"));
    assert(restauree.enAttente() && suivi["etat"] == "En attente de confirmation");
    assert(restauree.getTemperatureConsigne() == 20);

    // Ancien format de la zone 1 : « oneCfg » est le nom historique en NVS.
    Preferences ancien;
    ancien.begin("oneCfg", false);
    ancien.remove("demandeV1");
    ancien.putBool("progPending", true);
    ancien.end();
    Zone migree(ID_ZONE_1, banc.mqtt);
    migree.setSource(Zone::CONNECT);
    migree.loadConfig();
    assert(migree.programmationEnvoiEnAttente() && !migree.programmationRecue());
    Zone apresMigration(ID_ZONE_1, banc.mqtt);
    apresMigration.setSource(Zone::CONNECT);
    apresMigration.loadConfig();
    assert(apresMigration.nonConfirmee() && !apresMigration.enAttente());
    assert(apresMigration.demande().programmeConnu);
    auto programme = programmeReduit();
    programme.dimanche[0] = 0x55;
    banc.z1.modifierProgrammation(programme);
    for(uint32_t fin : {135000U, 280000U, 430000U, 575000U, 745000U}) avancer(banc, fin);
    assert(banc.z1.programmationNonConfirmee() && banc.z1.programmeEditeConnu());
    assert(banc.z1.programmeEdite().dimanche[0] == 0x55 && banc.z1.getProgrammation().dimanche[0] != 0x55);
    assert(std::memcmp(&migree.programmeEdite(), &banc.z1.getProgrammation(), sizeof(Zone::Programmation)) == 0);
}

void verifierConsigneApresEchecProgramme() {
    for(bool redemarrage : {false, true}) {
        Banc banc;
        preparerConnect(banc);
        auto semaine = programmeReduit();
        semaine.dimanche[0] = 0x55;
        semaine.samedi[5] = 0xA7;
        banc.z1.modifierProgrammation(semaine);
        assert(banc.z1.appliquerConsigne(24));
        for(uint32_t fin : {135000U, 280000U, 430000U, 575000U, 745000U}) avancer(banc, fin);
        assert(banc.z1.programmationNonConfirmee());

        Zone restauree(ID_ZONE_1, banc.mqtt);
        if(redemarrage) {
            restauree.setSource(Zone::CONNECT);
            restauree.begin();
            restauree.setPilotageActif(true);
        }
        Zone& zone = redemarrage ? restauree : banc.z1;
        assert(zone.programmationNonConfirmee() && zone.appliquerConsigne(21));
        assert(zone.programmationEnvoiEnAttente());
        assert(std::memcmp(&zone.programmeEdite(), &semaine, sizeof(semaine)) == 0);
        assert(zone.getProgrammation().dimanche[0] == 0 && zone.getTemperatureConfort() == 20);

        // Le bloc A154 du réessai associe la dernière consigne à toute la semaine saisie.
        for(uint32_t fin : {885000U, 1030000U, 1175000U, 1345000U, 1490000U}) {
            avancer(banc, fin);
            zone.actualiserLivraison();
        }
        assert(zone.programmationNonConfirmee() && zone.reessayer());
        const auto bloc = zone.blocDemande();
        assert(bloc.confort.toFloat() == 21 && std::memcmp(&bloc.programme, &semaine, sizeof(semaine)) == 0);
        assert(zone.reconnaitreReglages(reinterpret_cast<const byte*>(&bloc), sizeof(bloc)));
        assert(zone.getTemperatureConfort() == 21 && !zone.programmationNonConfirmee());
        assert(std::memcmp(&zone.getProgrammation(), &semaine, sizeof(semaine)) == 0);
    }
}

void verifierPartageRadio() {
    Banc banc;
    preparerConnect(banc);
    banc.config.useZone2(true);
    initialiser(banc.z2, Zone::CONNECT);
    banc.z2.setMode(Zone::CONFORT);
    banc.z2.setProgrammation(programmeReduit(), true);
    assert(banc.z1.appliquerConsigne(21) && banc.z2.appliquerConsigne(22));
    // Un statut Z2 reçu avec cinq secondes de retard ne décale pas la fenêtre commune.
    avancer(banc, 27000);
    observer(banc, statut(ID_ZONE_2));
    avancer(banc, 119349);
    assert(emissions.empty());
    avancer(banc, 119350);
    assert(emissions.size() == 1 && emissions.back()[4] == ID_ZONE_1);
    avancer(banc, 120349);
    assert(emissions.size() == 1);
    avancer(banc, 120350);
    assert(emissions.size() == 2 && emissions.back()[4] == ID_ZONE_1);
    avancer(banc, 121350);
    assert(emissions.size() == 3 && emissions.back()[4] == ID_ZONE_1);
    avancer(banc, 122350);
    assert(emissions.size() == 4 && emissions.back()[4] == ID_ZONE_1);
    const auto& tx = emissions.back();
    Trame accuse = {0x80, ID_ZONE_1, 0x12, tx[3], 0xFE, 0x17};
    accuse.insert(accuse.end(), tx.begin() + 14, tx.end());
    observer(banc, accuse);
    avancer(banc, 123350);
    assert(emissions.size() == 4 && banc.z2.tentative() == 1);
    avancer(banc, 263349);
    assert(emissions.size() == 4);
    banc.radio.suspend(FrisquetRadio::Pause::HttpOta, true);
    avancer(banc, 263350);
    banc.radio.suspend(FrisquetRadio::Pause::HttpOta, false);
    avancer(banc, 274000);
    assert(emissions.size() == 4);
    banc.z1.setTemperatureReduit(18);
    assert(banc.z1.demande().reduit == 18);
}

void verifierRattrapageZonesSecondaires() {
    Banc banc;
    preparerConnect(banc);
    banc.config.useZone2(true);
    initialiser(banc.z2, Zone::CONNECT);
    banc.z2.setMode(Zone::HORS_GEL);
    banc.z2.setTemperatureHorsGel(8);
    banc.z2.setProgrammation(programmeReduit(), true);
    avancer(banc, 23000);
    observer(banc, statut(ID_ZONE_2));
    assert(banc.z2.appliquerPreset("Confort"));

    // 1re fenêtre : salve courte de 5 trames à 1 000 ms [-1,5 s ; +3,1 s).
    for(uint32_t delta = 119000; delta <= 129000; delta += 100) avancer(banc, delta);
    assert(emissions.size() == 5);
    assert(std::all_of(emissions.begin(), emissions.end(),
                       [](const Trame& trame) { return trame[4] == ID_ZONE_2; }));

    // 2e fenêtre élargie à [-4,5 s ; +5,5 s) : 10 trames, puis 3e fenêtre à [-8,5 s ; +11,5 s) : 20 trames.
    avancer(banc, 260349);
    assert(emissions.size() == 5);
    for(uint32_t delta = 260350; delta <= 276000; delta += 100) avancer(banc, delta);
    assert(emissions.size() == 15);
    avancer(banc, 400349);
    assert(emissions.size() == 15);
    for(uint32_t delta = 400350; delta <= 426000; delta += 100) avancer(banc, delta);
    assert(emissions.size() == 35);
}

void verifierCinqFenetres() {
    Banc banc;
    // Le compteur monotone reboucle avant la première fenêtre.
    tempsMs = 0xffff0000;
    preparerConnect(banc);
    assert(banc.z1.appliquerConsigne(21));
    avancer(banc, 4000);
    observer(banc, statut()); // Répétition dans le même cycle : ignorée.
    avancer(banc, 50000);
    observer(banc, statut()); // Statut hors phase [8 s, 17 s] : rejeté.
    const uint32_t debuts[] = {119350U, 260350U, 400350U, 544350U, 712350U};
    const unsigned attendus[] = {5U, 10U, 20U, 20U, 20U};
    for(unsigned f = 0; f < 5; ++f) {
        const uint32_t debut = debuts[f];
        const size_t avant = emissions.size();
        avancer(banc, debut - 1);
        assert(emissions.size() == avant);
        for(uint32_t t = debut; t <= debut + 26000; t += 100) avancer(banc, t);
        assert(emissions.size() == avant + attendus[f]);
        if (f < 4) assert(banc.z1.enAttente());
    }
    // 5 + 10 + 20 + 20 + 20 = 75 trames au lieu de 230 sur un échec complet de 5 fenêtres.
    assert(emissions.size() == 75 && banc.z1.nonConfirmee());
    assert(banc.z1.reessayer() && banc.z1.enAttente());
}

void verifierCycleSansNouveauStatut() {
    Banc banc;
    preparerConnect(banc);
    avancer(banc, 565000);
    assert(banc.z1.appliquerConsigne(21));
    auto suivi = lireJson(banc.z1.suiviJson());
    assert(suivi["tentative"] == 1 && suivi["restant_ms"] == 163950);
    avancer(banc, 719349);
    assert(emissions.empty());
    avancer(banc, 719350);
    assert(emissions.size() == 1);
}

void verifierChangementCycleToutesZones() {
    for(uint32_t origine : {0U, 0xffff0000U}) {
        for(unsigned numero : {1U, 2U, 3U}) {
            for(bool quatreFenetres : {false, true}) {
                Banc banc;
                tempsMs = origine;
                preparerConnect(banc);
                banc.config.useZone2(true);
                banc.config.useZone3(true);
                Zone& zone = numero == 1 ? banc.z1 : numero == 2 ? banc.z2 : banc.z3;
                const byte id = ID_ZONE_1 + numero - 1;
                const uint32_t phases[] = {0, 23000, 60000};
                const uint32_t decalage = phases[numero - 1];
                if(numero != 1) {
                    initialiser(zone, Zone::CONNECT);
                    zone.setMode(Zone::CONFORT);
                    zone.setProgrammation(programmeReduit(), true);
                    avancer(banc, decalage);
                    observer(banc, statut(id));
                }
                if(quatreFenetres) {
                    assert(zone.appliquerConsigne(21));
                    for(uint32_t debut : {119350U, 260350U, 400350U, 544350U}) {
                        for(uint32_t delta : {0U, 1000U, 2000U, 26000U}) avancer(banc, debut + delta);
                    }
                    assert(emissions.size() == 12 && zone.tentative() == 5);
                } else {
                    avancer(banc, 565000);
                    assert(zone.appliquerConsigne(21) && zone.tentative() == 1);
                }
                const size_t avant = emissions.size();
                avancer(banc, 600000);
                observer(banc, statut(ID_ZONE_1));
                if (decalage) {
                    avancer(banc, 600000 + decalage);
                    observer(banc, statut(id));
                }
                assert(zone.tentative() == (quatreFenetres ? 5 : 1));
                const uint32_t prochainDepart = quatreFenetres ? 712350U : 719350U;
                avancer(banc, prochainDepart - 1);
                assert(emissions.size() == avant);
                for(uint32_t delta : {0U, 1000U, 2000U}) {
                    avancer(banc, prochainDepart + delta);
                    assert(emissions.size() == avant + delta / 1000 + 1);
                    assert(emissions.back()[4] == id);
                }
                avancer(banc, prochainDepart + 26000);
                if(quatreFenetres) assert(zone.nonConfirmee());
                else assert(zone.enAttente() && zone.tentative() == 2);
                avancer(banc, prochainDepart + 27000);
                assert(emissions.size() == avant + 3);
            }
        }
    }
}

void verifierOrdreCommandes() {
    Banc banc;
    preparerConnect(banc);
    banc.config.useZone2(true);
    banc.config.useZone3(true);
    banc.config.useSatelliteZ2(true);
    banc.config.useSatelliteZ3(true);
    initialiser(banc.z2, Zone::CONNECT);
    initialiser(banc.z3, Zone::CONNECT);
    for(Zone* zone : {&banc.z2, &banc.z3}) {
        zone->setMode(Zone::CONFORT);
        zone->setProgrammation(programmeReduit(), true);
    }
    avancer(banc, 23000);
    observer(banc, statut(ID_ZONE_2));
    avancer(banc, 60000);
    observer(banc, statut(ID_ZONE_3));
    // Trois demandes à la même milliseconde, en ordre différent des numéros de zone.
    // Un délai MQTT de 150 ms lors du report de Z1/Z3 ne doit jamais réduire l'espacement < 1 000 ms.
    assert(banc.z2.appliquerConsigne(22) && banc.z1.appliquerConsigne(21) && banc.z3.appliquerConsigne(23));
    avancer(banc, 119349);
    assert(emissions.empty());
    delaiPublicationMqttMs = 150;
    avancer(banc, 119350);
    delaiPublicationMqttMs = 0;
    assert(emissions.size() == 1 && emissionsMs[0] == banc.origine + 119500U);
    for(uint32_t delta = (emissionsMs[0] - banc.origine) + 50U; delta <= 129000U; delta += 50U) {
        avancer(banc, delta);
    }
    assert(emissions.size() >= 4 && emissions.size() <= 5);
    for(size_t k = 1; k < emissionsMs.size(); ++k) {
        assert(emissionsMs[k] - emissionsMs[k - 1] >= 1000U);
    }
    for(const auto& trame : emissions) assert(trame[4] == ID_ZONE_2);
    assert(banc.z1.tentative() == 1 && banc.z3.tentative() == 1);

    // Sans réponse de Z2 (tentative 2 élargie dès 260 350 ms), Z1 garde la priorité FIFO.
    const size_t apresZ2 = emissions.size();
    avancer(banc, 260350);
    assert(emissions.size() == apresZ2 && banc.z2.tentative() == 2);
    avancer(banc, 263350);
    assert(emissions.size() == apresZ2 + 1 && emissions.back()[4] == ID_ZONE_1);
    const Zone::BlocZone bloc = banc.z1.blocDemande();
    assert(banc.z1.reconnaitreReglages(reinterpret_cast<const byte*>(&bloc), sizeof(bloc)));
    // Une demande qui arrive après l'accusé respecte aussi la réservation du réveil.
    assert(banc.z1.appliquerConsigne(24));
    avancer(banc, 264350);
    assert(emissions.size() == apresZ2 + 1);
    avancer(banc, 404350);
    assert(emissions.size() == apresZ2 + 1);
    avancer(banc, 407350);
    assert(emissions.size() == apresZ2 + 2 && emissions.back()[4] == ID_ZONE_3);
    for(uint32_t t = 408350; t <= 416000; t += 1000) avancer(banc, t);
    avancer(banc, 548350);
    assert(emissions.back()[4] == ID_ZONE_2);
}

void verifierAccuseIntermediaire() {
    Banc banc;
    preparerConnect(banc);
    assert(banc.z1.appliquerConsigne(21));
    // Garde de politesse radio : 120 ms de silence après une réception valide.
    avancer(banc, 119310);
    reception = {0x80, 0x25, 0x11, 0x01, 0x01, 0x03, 0xA0, 0x29, 0x00, 0x01};
    byte tamponRx[32] = {};
    assert(banc.radio.readData(tamponRx, sizeof(tamponRx)) == RADIOLIB_ERR_NONE);
    avancer(banc, 119350); // +40 ms < 120 ms : émission différée.
    assert(emissions.empty());
    avancer(banc, 119430); // +120 ms : premier essai émis.
    assert(emissions.size() == 1);
    auto& tx = emissions.at(0);
    Trame accuse = {0x80, 8, 0x12, tx[3], 0xFE, 0x17};
    accuse.insert(accuse.end(), tx.begin() + 14, tx.end());
    auto incorrect = accuse;
    ++incorrect[3];
    observer(banc, incorrect);
    incorrect = accuse;
    ++incorrect[7];
    observer(banc, incorrect);
    incorrect = accuse;
    ++incorrect[2];
    observer(banc, incorrect);
    for(uint32_t delta : {120430U, 121430U, 122430U}) avancer(banc, delta);
    assert(emissions.size() == 4);
    // Même l'accusé du premier envoi est reconnu après plusieurs tours.
    observer(banc, accuse);
    avancer(banc, 123430);
    assert(emissions.size() == 4 && banc.z1.enAttente() && banc.z1.getTemperatureConfort() == 20);
    avancer(banc, 130000);
    avancer(banc, 260350);
    observer(banc, accuse); // Ancien message, ne coupe pas la nouvelle fenêtre.
    avancer(banc, 261350);
    assert(emissions.size() == 6);
    accuse[0] = 0x7e;
    accuse[1] = 0x80;
    accuse[2] = 0xac;
    accuse[4] = 0x88;
    assert(banc.connect.onReceive(accuse.data(), accuse.size()) && !banc.z1.enAttente());
    avancer(banc, 262350);
    assert(emissions.size() == 6 && banc.z1.getTemperatureConfort() == 21);
    // Même sans statut préalable (_statutConnu == false), un accusé 0xFE valide coupe la salve,
    // la réponse A029 resynchronise l'horloge passivement, et la confirmation journalise la mesure.
    {
        Banc sansStatut;
        preparerConnect(sansStatut);
        RadioSchedule::clearZ1PeriodicStatus();
        sansStatut.z1.oublierStatut();
        assert(!sansStatut.z1.statutConnu());
        assert(sansStatut.z1.appliquerConsigne(21));
        avancer(sansStatut, 121000);
        assert(emissions.size() == 1);
        const auto& premier = emissions.back();
        Trame ackSat = {0x80, ID_ZONE_1, 0x34, premier[3], 0xFE, 0x17};
        ackSat.insert(ackSat.end(), premier.begin() + 14, premier.end());
        observer(sansStatut, ackSat);
        avancer(sansStatut, 122000);
        assert(emissions.size() == 1); // Salve stoppée dès 0xFE.
        Trame ackFinal = {0x7e, 0x80, 0xac, premier[3], 0x88, 0x17};
        ackFinal.insert(ackFinal.end(), premier.begin() + 14, premier.end());
        journal.clear();
        avancer(sansStatut, 122855);
        // Un délai MQTT de 150 ms pendant confirmerCommande() ne doit pas gonfler delai_ack_ms (1855 ms, pas 2005 ms).
        delaiPublicationMqttMs = 150;
        assert(sansStatut.connect.onReceive(ackFinal.data(), ackFinal.size()));
        delaiPublicationMqttMs = 0;
        bool mesureTrouvee = false;
        for (const auto& ligne : journal) {
            if (ligne.find("Zone 1 mesure confirmation : fenetre=1/5 essai=1") != std::string::npos
                && ligne.find("delai_ack_ms=1855 sat=0x08/0x34") != std::string::npos) {
                mesureTrouvee = true;
            }
        }
        assert(mesureTrouvee);

        // Si la trace d'émission a été évincée (ex. accusé tardif d'une ancienne fenêtre), ne jamais annoncer delai_ack_ms=0.
        Banc evince;
        preparerConnect(evince);
        RadioSchedule::clearZ1PeriodicStatus();
        evince.z1.oublierStatut();
        assert(evince.z1.appliquerConsigne(22));
        avancer(evince, 121000);
        const auto ancien = emissions.back();
        for (uint32_t f = 0; f < 3; ++f) {
            const uint32_t base = 110000U + f * 144000U;
            for (uint32_t t = base; t < base + 30000U; t += 450U) avancer(evince, t);
        }
        Trame ackAncien = {0x7e, 0x80, 0xac, ancien[3], 0x88, 0x17};
        ackAncien.insert(ackAncien.end(), ancien.begin() + 14, ancien.end());
        journal.clear();
        assert(evince.connect.onReceive(ackAncien.data(), ackAncien.size()));
        bool inconnuTrouve = false;
        for (const auto& ligne : journal) {
            if (ligne.find("Zone 1 mesure confirmation :") != std::string::npos
                && ligne.find("essai=inconnu") != std::string::npos
                && ligne.find("delai_ack_ms=inconnu") != std::string::npos) {
                inconnuTrouve = true;
            }
        }
        assert(inconnuTrouve);

        // Resynchronisation passive sur une réponse chaudière A029 suivant la requête du satellite.
        // Une réponse provenant de 0x84 à une requête adressée à 0x80 doit être rejetée.
        heureConnue = false;
        assert(!sansStatut.config.boilerIdKnown());
        RadioSchedule::resetClockSync();
        avancer(sansStatut, 612000);
        Trame req = statut(ID_ZONE_1); // Adressée à 0x80
        observer(sansStatut, req);
        Trame repMauvaisId(49, 0);
        repMauvaisId[0] = ID_ZONE_1; repMauvaisId[1] = 0x84; repMauvaisId[2] = req[2]; repMauvaisId[3] = req[3];
        repMauvaisId[4] = 0x81; repMauvaisId[5] = 0x17; repMauvaisId[6] = 42;
        const byte dateBcd[6] = {0x26, 0x10, 0x25, 0x00, 0x10, 0x12};
        std::memcpy(repMauvaisId.data() + 11, dateBcd, 6);
        avancer(sansStatut, 612040);
        observer(sansStatut, repMauvaisId);
        assert(!heureConnue && sansStatut.config.boilerId() == 0x80 && !sansStatut.config.boilerIdKnown());

        Trame rep(49, 0);
        rep[0] = ID_ZONE_1; rep[1] = 0x80; rep[2] = req[2]; rep[3] = req[3]; rep[4] = 0x81; rep[5] = 0x17; rep[6] = 42;
        std::memcpy(rep.data() + 11, dateBcd, 6);
        avancer(sansStatut, 612060);
        observer(sansStatut, rep);
        assert(heureConnue && sansStatut.config.boilerIdKnown() && sansStatut.config.boilerId() == 0x80);
    }
}

void verifierSynchronisation() {
    Banc banc;
    preparerConnect(banc);
    RadioSchedule::clearZ1PeriodicStatus();
    banc.config.useZone3(true);
    initialiser(banc.z3, Zone::CONNECT);
    banc.z3.setMode(Zone::CONFORT);
    banc.z3.setProgrammation(programmeReduit(), true);
    heureConnue = false;
    assert(banc.z3.appliquerConsigne(21));
    observer(banc, statut(ID_ZONE_3));
    avancer(banc, 120000);
    assert(emissions.empty() && lireJson(banc.z3.suiviJson())["synchronisation"] == true);
    avancer(banc, 610000);
    assert(banc.z3.nonConfirmee() && banc.z3.reessayer());
    const byte bcdTardif[6] = {0x26, 0x10, 0x25, 0x00, 0x02, 0x23};
    tempsMs = banc.origine + 610000;
    assert(banc.connect.setDateRecue(bcdTardif));
    avancer(banc, 610000);
    assert(emissions.empty());
    avancer(banc, 610000 + 131999);
    assert(emissions.empty());
    avancer(banc, 610000 + 132000);
    assert(emissions.size() == 1 && emissions.back()[4] == ID_ZONE_3);

    // Changement d'heure d'automne (-3 600 s, 03:00 → 02:00) : replanifier la fenêtre
    // en attente sans la bloquer pendant 62 minutes ni consommer une tentative.
    {
        Banc automne;
        preparerConnect(automne);
        RadioSchedule::clearZ1PeriodicStatus();
        automne.z1.oublierStatut();
        automne.origine = tempsMs = 100000;
        const byte avant03h[6] = {0x26, 0x10, 0x25, 0x02, 0x59, 0x58};
        assert(automne.connect.setDateRecue(avant03h));
        assert(automne.z1.appliquerConsigne(22));
        const uint32_t restantAvant = lireJson(automne.z1.suiviJson())["restant_ms"];
        assert(restantAvant >= 142000U && restantAvant <= 143000U);
        avancer(automne, 13000); // 03:00:11 avant le recul d'une heure.
        Trame req = statut(ID_ZONE_1);
        observer(automne, req);
        Trame rep(49, 0);
        rep[0] = ID_ZONE_1; rep[1] = 0x80; rep[2] = req[2]; rep[3] = req[3]; rep[4] = 0x81; rep[5] = 0x17; rep[6] = 42;
        const byte apresRecul[6] = {0x26, 0x10, 0x25, 0x02, 0x00, 0x12};
        std::memcpy(rep.data() + 11, apresRecul, 6);
        avancer(automne, 13060);
        observer(automne, rep);
        const uint32_t restantApres = lireJson(automne.z1.suiviJson())["restant_ms"];
        assert(restantApres >= 127000U && restantApres <= 131000U && automne.z1.tentative() == 1);
        for (uint32_t t = 131000; t <= 136000; t += 100) avancer(automne, t);
        assert(!emissions.empty() && emissions.back()[4] == ID_ZONE_1 && automne.z1.tentative() == 1);

        // Un accusé 0xFE retardé d'un réveil antérieur replanifié (même tentative == 1, mais autre _idReveil)
        // ne doit jamais interrompre la salve de la nouvelle fenêtre.
        Banc ackAncienReveil;
        preparerConnect(ackAncienReveil);
        RadioSchedule::clearZ1PeriodicStatus();
        ackAncienReveil.z1.oublierStatut();
        ackAncienReveil.origine = tempsMs = 300000;
        const byte avantSaut[6] = {0x26, 0x10, 0x25, 0x03, 0x02, 0x11};
        assert(ackAncienReveil.connect.setDateRecue(avantSaut));
        assert(ackAncienReveil.z1.appliquerConsigne(22));
        avancer(ackAncienReveil, 100); // 1re trame émise dans l'ancien réveil (tentative == 1).
        assert(emissions.size() == 1 && ackAncienReveil.z1.tentative() == 1);
        const auto trameAncienReveil = emissions.back();
        // Recul d'une heure à 02:02:10 : nouveau _idReveil, toujours tentative == 1.
        const byte apresSaut[6] = {0x26, 0x10, 0x25, 0x02, 0x02, 0x10};
        tempsMs = ackAncienReveil.origine + 500;
        assert(ackAncienReveil.connect.setDateRecue(apresSaut));
        ackAncienReveil.z1.actualiserLivraison();
        assert(ackAncienReveil.z1.tentative() == 1);
        avancer(ackAncienReveil, 1500); // 1re trame de la nouvelle fenêtre.
        assert(emissions.size() == 2);
        Trame ackRetarde = {0x80, ID_ZONE_1, 0x34, trameAncienReveil[3], 0xFE, 0x17};
        ackRetarde.insert(ackRetarde.end(), trameAncienReveil.begin() + 14, trameAncienReveil.end());
        observer(ackAncienReveil, ackRetarde); // Doit être ignoré (ancien _idReveil).
        for (uint32_t t = 2500; t <= 6000; t += 500) avancer(ackAncienReveil, t);
        assert(emissions.size() == 6); // La nouvelle fenêtre émet bien ses 5 trames complètes (1 + 5 = 6).
    }

    // Le recalage fin sur Z1 reste exact même quand la réponse A029 reçue 60 ms plus tard
    // décale l'horloge locale de plus de 500 ms par arrondi BCD à la seconde entière.
    {
        Banc resync;
        preparerConnect(resync);
        RadioSchedule::clearZ1PeriodicStatus();
        resync.z1.oublierStatut();
        resync.origine = tempsMs = 200000;
        const byte rapide[6] = {0x26, 0x10, 0x25, 0x00, 0x00, 0x12};
        assert(resync.connect.setDateRecue(rapide));
        avancer(resync, 400); // Horloge locale à 00:00:12,400 (+750 ms sur la phase nominale 11,650 s).
        Trame req = statut(ID_ZONE_1);
        observer(resync, req);
        Trame rep(49, 0);
        rep[0] = ID_ZONE_1; rep[1] = 0x80; rep[2] = req[2]; rep[3] = req[3]; rep[4] = 0x81; rep[5] = 0x17; rep[6] = 42;
        const byte bcd11[6] = {0x26, 0x10, 0x25, 0x00, 0x00, 0x11}; // Pas de -1 460 ms (arrondi BCD).
        std::memcpy(rep.data() + 11, bcd11, 6);
        avancer(resync, 460);
        observer(resync, rep);
        assert(resync.z1.appliquerConsigne(21));
        avancer(resync, 400 + 119349);
        assert(emissions.empty());
        avancer(resync, 400 + 119350);
        assert(emissions.size() == 1);
    }

    // Une réponse A029 peut régler l'heure avant l'association du Connect (ou sans aucun appel
    // intermédiaire pendant 49,7 jours). Sans nouvelle date, les références doivent expirer même
    // si l'association ou la reprise a lieu une minute après un tour complet de millis().
    for (bool avecBoucle : {true, false}) {
        Banc attente;
        RadioSchedule::resetClockSync();
        attente.config.useConnect(true);
        attente.config.boilerId(0x80);
        attente.connect.setIdAssociation(0xff);
        initialiser(attente.z1, Zone::CONNECT);
        tempsMs = 10000;
        const Trame req = statut(ID_ZONE_1);
        observer(attente, req);
        Trame rep(49, 0);
        rep[0] = ID_ZONE_1; rep[1] = 0x80; rep[2] = req[2]; rep[3] = req[3];
        rep[4] = 0x81; rep[5] = 0x17; rep[6] = 42;
        const byte date[6] = {0x26, 0x10, 0x25, 0, 0, 0x10};
        std::memcpy(rep.data() + 11, date, 6);
        tempsMs += 60;
        observer(attente, rep);
        assert(timeStatus() != timeNotSet);
        const uint32_t debut = tempsMs;
        const time_t epoch = ::now();
        const uint64_t fin = (1ULL << 32) + 60000ULL;
        if (avecBoucle) {
            for (uint64_t t = 0; t < fin; t += 60000ULL) {
                tempsMs = debut + static_cast<uint32_t>(t);
                heureChaudiere = epoch + t / 1000;
                attente.connect.loop();
                attente.connect.envoiZones();
            }
        }
        assert(emissions.empty());
        tempsMs = debut + static_cast<uint32_t>(fin);
        heureChaudiere = epoch + fin / 1000;
        attente.connect.setIdAssociation(0xac);
        attente.radio.setNetworkID(NetworkID{0x01, 0x02, 0x03, 0x04});
        attente.connect.envoiZones();
        assert(RadioSchedule::clockNeedsSync(tempsMs));
        assert(!RadioSchedule::hasFineWakeReference(tempsMs));
    }

    // Après expiration de la référence fine Z1 (> 25 min), un bouclage complet de millis()
    // (~49,7 jours, 2^32 ms) sans nouveau statut Z1 mais avec resynchronisations régulières
    // de l'horloge chaudière ne doit jamais réactiver l'ancien décalage de +2 s.
    {
        Banc rollover;
        preparerConnect(rollover);
        RadioSchedule::resetClockSync();
        rollover.z1.oublierStatut();
        rollover.origine = tempsMs = 500000;
        const byte initDate[6] = {0x26, 0x10, 0x25, 0x00, 0x00, 0x13};
        assert(rollover.connect.setDateRecue(initDate));
        const uint32_t epoch0 = ::now();
        avancer(rollover, 650); // Statut Z1 à 00:00:13,650 (+2 000 ms par rapport à 11,650 s).
        Trame req = statut(ID_ZONE_1);
        observer(rollover, req);
        // Parcourir 2^32 ms (~49,7 jours) par pas de 35 min avec resynchronisation régulière, sans Z1.
        uint64_t totalMs = 650;
        while (totalMs < (1ULL << 32)) {
            const uint64_t step = std::min<uint64_t>(35ULL * 60ULL * 1000ULL, (1ULL << 32) - totalMs);
            totalMs += step;
            tempsMs = rollover.origine + static_cast<uint32_t>(totalMs);
            const uint32_t ep = epoch0 + static_cast<uint32_t>(totalMs / 1000ULL);
            heureChaudiere = ep;
            int32_t drift = 0; uint32_t elapsed = 0;
            RadioSchedule::recordClockSync(ep, tempsMs, drift, elapsed);
        }
        // Caler exactement à phase :x0:00,000 avec tempsMs revenu dans [z.atMs, z.atMs + 10 min].
        const uint32_t epNow = epoch0 + static_cast<uint32_t>(totalMs / 1000ULL);
        const uint32_t alignSec = (600U - (epNow % 600U)) % 600U;
        totalMs += static_cast<uint64_t>(alignSec) * 1000ULL;
        tempsMs = rollover.origine + static_cast<uint32_t>(totalMs);
        const uint32_t epAligned = epoch0 + static_cast<uint32_t>(totalMs / 1000ULL);
        heureChaudiere = epAligned;
        int32_t drift = 0; uint32_t elapsed = 0;
        RadioSchedule::recordClockSync(epAligned, tempsMs, drift, elapsed);
        assert(uint32_t(tempsMs - (rollover.origine + 650U)) <= RadioSchedule::z1FineValidityMs);
        assert(rollover.z1.appliquerConsigne(22));
        // Ouverture nominale sans décalage (+0 ms) : 02:12,500 − 1,500 s = 131 000 ms (et non 133 000 ms).
        emissions.clear();
        const uint32_t tAlign = tempsMs;
        tempsMs = tAlign + 130999;
        heureChaudiere = epAligned + 130;
        rollover.connect.envoiZones();
        assert(emissions.empty());
        tempsMs = tAlign + 131000;
        heureChaudiere = epAligned + 131;
        rollover.connect.envoiZones();
        assert(emissions.size() == 1 && emissions.back()[4] == ID_ZONE_1);
    }
}

void verifierTemperatureFumeesNonRenseignee() {
    Banc banc;
    banc.chaudiere.begin();
    const String sujet = "frisquet/chaudiere/temperatureFumees";
    auto publier = [&](float temperature) {
        banc.chaudiere.setTemperatureFumees(temperature);
        banc.chaudiere.publishMqtt();
    };

    publier(53.5f);
    assert(publications.at(sujet) == "53.50");
    publier(0.0f);
    assert(isnan(banc.chaudiere.getTemperatureFumees()));
    assert(publications.at(sujet) == "None");
    publier(0.05f);
    assert(publications.at(sujet) == "0.05");
}

void verifierRepriseConsommation() {
    Banc banc;
    auto& chaudiere = banc.chaudiere;
    chaudiere.begin();
    const String chauffage = "frisquet/chaudiere/consommationChauffage";
    const String ecs = "frisquet/chaudiere/consommationECS";
    // Conserver les nombres bruts et les cumuls annuels, même sans date.
    const String annuelChauffage = "frisquet/chaudiere/consommationAnnuelleChauffage";
    const String annuelEcs = "frisquet/chaudiere/consommationAnnuelleECS";
    courtierDisponible = false;
    chaudiere.setConsommationAnnuelle(40000, 7);
    chaudiere.setConsommationVeille(17, 0, 0);
    chaudiere.publishMqtt();
    assert(!publications.count(chauffage) && !publications.count(annuelChauffage));
    courtierDisponible = true;
    chaudiere.publishMqtt();
    chaudiere.publishMqtt();
    assert(publications.at(chauffage) == "17.00" && publications.at(ecs) == "0.00");
    assert(publications.at(annuelChauffage) == "40000" && publications.at(annuelEcs) == "7");
    for (const auto& sujet : {chauffage, ecs, annuelChauffage, annuelEcs})
        assert(nombrePublications.at(sujet) == 1);

    courtierDisponible = false;
    chaudiere.setConsommationVeille(18, 0, 0);
    chaudiere.publishMqtt();
    courtierDisponible = true;
    chaudiere.publishMqtt();
    chaudiere.publishMqtt();
    assert(publications.at(chauffage) == "18.00" && nombrePublications.at(chauffage) == 2);
    assert(nombrePublications.at(ecs) == 1);
}

void verifierStatistiquesConsommation() {
    Banc banc;
    auto& chaudiere = banc.chaudiere;
    chaudiere.begin();
    const String chauffage = "frisquet/chaudiere/consommationChauffage";
    const String ecs = "frisquet/chaudiere/consommationECS";
    const String releve = chauffage + "/releve", releveEcs = ecs + "/releve";
    for (const char* id : {"consommationChauffage", "consommationECS"}) {
        const auto config = lireJson(publications.at(String("homeassistant/sensor/openFrisio/") + id + "/config"));
        const String sujet = String("frisquet/chaudiere/") + id + "/releve";
        assert(config["state_topic"] == sujet.c_str() && config["json_attributes_topic"] == sujet.c_str());
        assert(config["state_class"] == "total" && config["unit_of_measurement"] == "kWh");
        assert(config["value_template"] == "{{ value_json.kwh }}");
        assert(config["last_reset_value_template"] ==
            "{{ as_datetime(value_json.date_consommation_estimee).replace(tzinfo=now().tzinfo).isoformat() }}");
        assert(config["json_attributes_template"] ==
            "{{ {'date_consommation_estimee': value_json.date_consommation_estimee} | tojson }}");
    }
    auto lire = [&](int16_t ch, int16_t eau, uint32_t jour) {
        chaudiere.setConsommationVeille(ch, eau, jour);
        chaudiere.publishMqtt();
    };
    auto verifier = [&](const String& sujet, const char* date, int valeur, unsigned nombre) {
        const auto doc = lireJson(publications.at(sujet));
        assert(doc["date_consommation_estimee"] == date && doc["kwh"].is<int>() && doc["kwh"] == valeur);
        assert(nombrePublications.at(sujet) == nombre);
    };
    lire(17, 0, 0);
    assert(!publications.count(releve) && !publications.count(releveEcs));

    lire(17, 0, 20818);
    verifier(releve, "2026-12-31", 17, 1);
    sujetRefuse = releve;
    lire(17, 0, 20819);
    verifier(releve, "2026-12-31", 17, 1);
    verifier(releveEcs, "2027-01-01", 0, 2);
    sujetRefuse.clear();
    chaudiere.publishMqtt();
    verifier(releve, "2027-01-01", 17, 2);
    assert(nombrePublications.at(chauffage) == 1);
    assert(nombrePublications.at(ecs) == 1);

    // Une correction dans le même cycle et deux publications indépendantes.
    sujetRefuse = chauffage;
    lire(18, 0, 20819);
    verifier(releve, "2027-01-01", 18, 3);
    assert(publications.at(chauffage) == "17.00");
    sujetRefuse.clear();
    chaudiere.publishMqtt();
    assert(publications.at(chauffage) == "18.00");
    lire(19, -1, 0);
    lire(20, 0, 20818);
    lire(-1, 0, 20820);
    verifier(releve, "2027-01-01", 18, 3);
    verifier(releveEcs, "2027-01-02", 0, 3);

    // Une reconnexion publie le dernier relevé valide encore en attente.
    courtierDisponible = false;
    lire(22, 3, 20821);
    lire(-1, 77, 0);
    courtierDisponible = true;
    chaudiere.publishMqtt();
    chaudiere.publishMqtt();
    verifier(releve, "2027-01-03", 22, 4);
    verifier(releveEcs, "2027-01-03", 3, 4);
}

void verifierPilotagePhysiqueEtPortail() {
    Banc banc;
    Zone& physique = banc.z1;
    initialiser(physique, Zone::SATELLITE_PHYSIQUE);
    physique.setPilotageActif(false);
    assert(!physique.appliquerPreset("Boost"));
    physique.confirmerMode(Zone::AUTO, 6);
    assert(publications.at("frisquet/z1/mode") == "Dérogation Réduit");
    physique.setPilotageActif(true);
    assert(!physique.appliquerPreset("Auto"));
    assert(physique.appliquerPreset("Boost"));
    assert(publications.at("frisquet/z1/mode") == "Dérogation Réduit");
    physique.confirmerMode();
    assert(publications.at("frisquet/z1/mode") == "Boost 1 h");

    auto raison = [&](Zone& zone, bool active) {
        return programmationReadOnlyReason(banc.config, banc.connect, zone, active);
    };
    banc.z2.setSource(Zone::SATELLITE_VIRTUEL);
    assert(raison(banc.z2, true).isEmpty() && !raison(banc.z2, false).isEmpty());
    assert(!raison(physique, true).isEmpty());
    initialiser(banc.z3, Zone::CONNECT);
    banc.config.useConnect(true);
    banc.config.useConnectPassive(true);
    assert(!raison(banc.z3, true).isEmpty());
    banc.config.useConnectPassive(false);
    assert(!raison(banc.z3, true).isEmpty());
    banc.connect.setIdAssociation(0xac);
    assert(!raison(physique, true).isEmpty() && !raison(banc.z3, true).isEmpty());
    banc.z3.setMode(Zone::CONFORT);
    assert(raison(banc.z3, true).isEmpty());
}
} // namespace

// Écriture A154 d'un satellite physique relayée au Connect actif, captée le
// 20 novembre (17:50:39) avec un mode 0x04 inconnu. Semaine remplacée par des zéros.
Trame ecritureRelayee(byte association, byte mode) {
    Trame trame = {0x7e,0x80,association,0x6c,ID_ZONE_1,0x17,
                   0xA1,0x54,0x00,0x15,0xA1,0x54,0x00,0x18,0x30,
                   0x8C,0x87,0x14,mode,0x21,0x00};
    trame.resize(63, 0x00);
    return trame;
}

void verifierModeInconnuAccuse() {
    for (bool passif : {false, true}) {
        Banc banc;
        preparerConnect(banc);
        banc.config.useConnectPassive(passif);
        Zone& z = banc.z1;
        emissions.clear();
        auto inconnu = ecritureRelayee(banc.connect.getIdAssociation(), 0x04);
        const bool traite = banc.connect.onReceive(inconnu.data(), inconnu.size());
        // Le mode inconnu n'est jamais appliqué à la zone.
        assert(z.getMode() == Zone::CONFORT && z.getTemperatureConfort() == 20);
        if (passif) {
            assert(!traite && emissions.empty());
        } else {
            // Accusé de 55 octets vers la chaudière, avec le bloc reçu.
            assert(traite && emissions.size() == 1);
            const Trame& accuse = emissions.back();
            const Trame entete = {0x80, 0x7e, banc.connect.getIdAssociation(), 0x6c, 0x88, 0x17, 48};
            assert(accuse.size() == 55 && std::equal(entete.begin(), entete.end(), accuse.begin()));
            assert(std::equal(accuse.begin() + 7, accuse.end(), inconnu.begin() + 15));
        }
        // Un mode connu reste appliqué, et accusé en Connect actif.
        auto automatique = ecritureRelayee(banc.connect.getIdAssociation(), Zone::AUTO);
        assert(banc.connect.onReceive(automatique.data(), automatique.size()));
        assert(z.getMode() == Zone::AUTO);
        assert(emissions.size() == (passif ? 0u : 2u));
    }
}

void verifierReserveEtRefusQuota() {
    Banc banc;
    preparerConnect(banc);
    assert(banc.z1.appliquerConsigne(21));
    const uint32_t debuts1[] = {119350U, 260350U, 400350U, 544350U, 712350U};
    for (uint32_t debut : debuts1) {
        for (uint32_t t = debut; t <= debut + 26000U; t += 100U) avancer(banc, t);
    }
    assert(emissions.size() == 75 && banc.z1.nonConfirmee());

    // Une 2e commande non confirmée dans la même heure plafonne ses salves à 2,4 s/h (104 trames de 63 o),
    // sans réarmer RX lors des refus, pour préserver 1,2 s/h aux lectures et accusés A154.
    assert(banc.z1.reessayer());
    const uint32_t debuts2[] = {856350U, 1000350U, 1144350U, 1312350U, 1456350U};
    unsigned rearmsPendantPlafond = 0;
    for (uint32_t debut : debuts2) {
        for (uint32_t t = debut; t <= debut + 26000U; t += 100U) {
            const size_t avantTx = emissions.size();
            const unsigned avantRearm = rearmsRx;
            avancer(banc, t);
            if (emissions.size() == avantTx) rearmsPendantPlafond += (rearmsRx - avantRearm);
        }
    }
    assert(emissions.size() == 104 && rearmsPendantPlafond == 0);

    // Malgré le plafond atteint par les salves de zone, l'accusé d'une écriture chaudière A154 passe grâce à la réserve.
    auto ecriture = ecritureRelayee(banc.connect.getIdAssociation(), Zone::AUTO);
    assert(banc.connect.onReceive(ecriture.data(), ecriture.size()));
    assert(emissions.size() == 105 && emissions.back().size() == 55);

    // Lorsque le plafond légal de 3,6 s/h est intégralement épuisé, un accusé A154 échoue immédiatement :
    // 0 émission radio, 0 réarmement RX et 0 ms de blocage (contre 36 essais et 2 040 ms auparavant).
    byte trameMax[63] = {};
    while (banc.radio.transmit(trameMax, sizeof(trameMax)) == RADIOLIB_ERR_NONE) {}
    const size_t txAvant = emissions.size();
    const unsigned rearmsAvant = rearmsRx;
    const uint32_t msAvant = tempsMs;
    auto ecritureSousQuotaEpuise = ecritureRelayee(banc.connect.getIdAssociation(), Zone::CONFORT);
    assert(!banc.connect.onReceive(ecritureSousQuotaEpuise.data(), ecritureSousQuotaEpuise.size()));
    assert(emissions.size() == txAvant && rearmsRx == rearmsAvant && tempsMs == msAvant);

    // Collecte initiale + lectures périodiques sans aucune réponse depuis le démarrage (~0,39 s/h
    // grâce au repli à 1 essai dès l'échec initial de 0x7541, sans remise à zéro du compteur) :
    // sur chaudière connue, une commande à la minute 47 (référence d'horloge périmée, 80 trames
    // programmées alors que le trafic de démarrage pèse encore dans l'heure glissante) émet ses 80 trames.
    Banc rxSourd;
    preparerConnect(rxSourd);
    rxSourd.config.boilerId(0x80);
    for (uint32_t t = 0; t < 2820000U; t += 100U) {
        avancer(rxSourd, t);
        rxSourd.connect.pollReads();
        rxSourd.connect.loop();
    }
    const size_t lecturesSansReponse = emissions.size();
    assert(lecturesSansReponse > 0 && lecturesSansReponse <= 130);
    assert(!RadioSchedule::hasFineWakeReference(tempsMs));
    assert(rxSourd.z1.appliquerConsigne(23));
    size_t tramesZone = 0;
    for (uint32_t t = 2820000U; t <= 3660000U; t += 100U) {
        const size_t n = emissions.size();
        avancer(rxSourd, t);
        rxSourd.connect.pollReads();
        rxSourd.connect.loop();
        for (size_t i = n; i < emissions.size(); ++i) {
            if (emissions[i].size() == 63) ++tramesZone;
        }
    }
    assert(tramesZone == 80U);

    // Redémarrage logiciel avec le budget horaire intégralement épuisé, suivi d'un statut Z1
    // passif (0xA029) entendu à t = 10 s alors que le quota est encore saturé : le réessai
    // refusé localement par ERR_DUTY_CYCLE ne consomme pas la relance unique, de sorte que
    // 0x7541..0x7BA8 sont bien lus dès l'expiration des tranches 61 minutes plus tard.
    {
        Banc redemarrageQuota;
        redemarrageQuota.config.useConnect(true);
        redemarrageQuota.config.boilerId(0x84);
        redemarrageQuota.connect.setIdAssociation(0xAC);
        initialiser(redemarrageQuota.z1, Zone::CONNECT);
        redemarrageQuota.chaudiere.begin();
        RadioSettings::DutyCycleTracker sat;
        for (uint32_t i = 0; i < 156U; ++i) sat.record(63, i * 10U);
        sat.restore(false, 0, true);
        redemarrageQuota.origine = tempsMs = 0;
        for (uint32_t t = 0; t <= 5000U; t += 50U) {
            tempsMs = t;
            redemarrageQuota.connect.pollReads();
            redemarrageQuota.connect.loop();
        }
        assert(emissions.empty() && timeStatus() == timeNotSet);
        tempsMs = 10000U;
        Trame reqZ1 = statut(ID_ZONE_1);
        reqZ1[0] = 0x84;
        observer(redemarrageQuota, reqZ1);
        Trame repZ1(49, 0);
        repZ1[0] = ID_ZONE_1; repZ1[1] = 0x84; repZ1[2] = reqZ1[2]; repZ1[3] = reqZ1[3];
        repZ1[4] = 0x81; repZ1[5] = 0x17; repZ1[6] = 42;
        const byte dateZ1[6] = {0x26, 0x10, 0x25, 0x00, 0x00, 0x10};
        std::memcpy(repZ1.data() + 11, dateZ1, 6);
        tempsMs = 10060U;
        observer(redemarrageQuota, repZ1);
        assert(timeStatus() != timeNotSet);
        redemarrageQuota.origine = tempsMs;
        for (uint32_t d = 0; d <= 5000U; d += 50U) {
            avancer(redemarrageQuota, d);
            redemarrageQuota.connect.pollReads();
            redemarrageQuota.connect.loop();
        }
        assert(emissions.empty());
        unsigned trames7541 = 0, trames7B70 = 0;
        size_t traite = 0;
        for (uint32_t d = 5050U; d <= 3900000U; d += 50U) {
            avancer(redemarrageQuota, d);
            redemarrageQuota.connect.pollReads();
            redemarrageQuota.connect.loop();
            while (traite < emissions.size()) {
                const auto& tx = emissions[traite++];
                if (tx.size() == 10 && tx[0] == 0x84 && tx[1] == 0x7E && tx[5] == 3) {
                    const uint16_t adr = (tx[6] << 8) | tx[7];
                    const unsigned octets = 2U * ((tx[8] << 8) | tx[9]);
                    if (adr == 0x7541) ++trames7541;
                    if (adr == 0x7B70) ++trames7B70;
                    reception.assign(7 + octets, 0);
                    reception[0] = tx[1]; reception[1] = tx[0]; reception[2] = tx[2];
                    reception[3] = tx[3]; reception[4] = 0x81; reception[5] = 3; reception[6] = octets;
                    if (adr == 0x7541) { reception[7] = 0x36; reception[8] = 2; reception[10] = 0x11; }
                    if (adr == 0xA02B && octets >= 6) {
                        const byte bcd[6] = {0x26, 0x10, 0x25, 0x01, 0x05, 0x00};
                        std::memcpy(reception.data() + 7, bcd, 6);
                    }
                    FrisquetRadio::receivedFlag = true;
                }
            }
        }
        assert(trames7541 == 1U && trames7B70 >= 1U);
    }
}

int main(int argc, char** argv) {
    verifierStatutChaudiereConnect();
    verifierProfilPac();
    verifierPacSansConnect();
    verifierRetraitPacApresRedemarrage();
    verifierModeEcsPacActif(false);
    verifierModeEcsPacActif(true);
    verifierTamponPac30Passif();
    assert(argc == 2);
    verifierCaptures(argv[1]);
    verifierLectureArchiveVide();
    verifierHistoriqueQuotidien();
    verifierRelectures();
    verifierConsignePendantObservation();
    verifierAttenteProgramme();
    verifierRepriseConnect();
    verifierConsigneApresEchecProgramme();
    verifierCreneaux();
    verifierOptions();
    verifierModesLocaux();
    verifierBoostTemporise();
    verifierDerogationApresRedemarrage();
    verifierAccuses();
    verifierModeInconnuAccuse();
    verifierPartageRadio();
    verifierRattrapageZonesSecondaires();
    verifierCinqFenetres();
    verifierAccuseIntermediaire();
    verifierCycleSansNouveauStatut();
    verifierChangementCycleToutesZones();
    verifierOrdreCommandes();
    verifierSynchronisation();
    verifierTemperatureFumeesNonRenseignee();
    verifierRepriseConsommation();
    verifierStatistiquesConsommation();
    verifierPilotagePhysiqueEtPortail();
    verifierReserveEtRefusQuota();
}
