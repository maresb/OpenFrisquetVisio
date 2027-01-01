# Historique des changements

## À venir

### Ajouts

- Boost de chauffage limité à une heure par défaut, avec des préréglages de
  30 minutes, 1 heure, 2 heures et 3 heures dans Home Assistant.

- Bouton « Détecter en écoutant » à côté du NetworkID (cartes Heltec) : il le trouve dans
  les échanges d'un satellite déjà associé, sans association et sans rien émettre
  ([#116](https://github.com/FreedomNX/OpenFrisio/issues/116)).

- Sans Connect, les températures de consigne de départ Z1, Z2 et Z3 sont lues dans
  les réponses de la chaudière aux satellites physiques (`A033`, `A038`, `A03D`),
  sans émission radio supplémentaire, hors pompe à chaleur.

- Option Wi-Fi « Désactiver le mode WPA3 Compatible » dans les paramètres, désactivée par défaut.
  Elle permet de tester la connexion sur les box concernées par la régression d'ESP-IDF 6.1.1 (#114).
  Selon la box, la connexion peut alors utiliser WPA2. Les firmwares sont compilés avec PlatformIO Espressif 32 9.0.0.

- Publication MQTT de `pacTemperatureSortieCondenseur` en °C (`0x7B7C`, sortie du condenseur).
- Sur pompe à chaleur, en diagnostic : la commande du débit condenseur en %
  (`0x7B8B`) et le temps de réchauffage ECS en minutes (`0x7BB3`), deux valeurs du
  menu Info de la PAC retrouvées en mémoire. La carte `PAC-TEAMAO4.md` décrit aussi
  la calibration quotidienne du débit (autocontrôle), la date de la prochaine
  antilégionelle et le recoupement des compteurs d'électricité du jour.
- Écran OLED et navigation par PRG sur les Heltec V4 et V4.3, avec les mêmes
  réglages et pages que sur la V3.
- Sur pompe à chaleur, en diagnostic : la pente du circuit 1, l'heure de
  l'autocontrôle quotidien et l'anti courts cycles de l'appoint, lus dans la copie
  des réglages (`0x7BA8`).
- Pompe à chaleur Frisquet (identifiant radio `0x84`, relevé sur une TEAMAO 4
  SWELL) : état du compresseur et du circulateur, températures et consignes du
  tampon et du ballon ECS, débit, fréquence, courant, demande de chauffe de la
  zone 1, énergies produites et consommées du jour, départs mini et maxi, publiés
  dans Home Assistant avec un Connect. En Connect passif, ces valeurs viennent des
  lectures de la box ; en Connect actif, le module lit lui-même les blocs `0x7B70`,
  `0x7AA8`, `0x7B8C` et `0x7BA8`. Le mode ECS utilise les codes de la PAC (`B9` Max,
  `99` Eco, `91` Eco+, `81` Stop) et les consommations chaudière ne sont plus lues.
  Si l'identifiant redevient `0x80`, les entités de la PAC sont retirées, même
  après un redémarrage. Le profil dépend uniquement de l'identifiant radio :
  `0x80` désigne une chaudière gaz, `0x84` une PAC. Les erreurs de lecture ne
  changent pas ce profil et ne déclenchent pas de lectures gaz sur une PAC.
  Les valeurs PAC connues sont republiées après une reconnexion MQTT même si
  aucune lecture n'a eu lieu durant la coupure.
- Sur pompe à chaleur, les entités propres au gaz (température CDC et fumées,
  puissances instantanées, consommations de la veille et de l'année) ne sont plus
  déclarées et Home Assistant les supprime, y compris quand l'identifiant `0x84`
  n'est connu qu'après le démarrage. L'état et l'anomalie s'appellent « État PAC »
  et « Anomalie PAC » (mêmes entités, historique conservé), le mode ECS ne propose
  que Max, Eco, Eco+ et Stop. Du bloc d'informations, seuls les zones (une valeur
  sans sonde reste inconnue au lieu de 127 °C), la température extérieure et celle
  du ballon ECS sont gardés ; la température de départ de la PAC (sortie du
  condenseur) remplace celle du corps de chauffe.
  Aucune consommation n'est collectée ni historisée, et les satellites virtuels ne
  lisent plus de température CDC.
- Sur PAC, l'état publié distingue « Production ECS », « Chauffage » (compresseur
  en marche), « En attente » et « Chauffage arrêté » (état `0x20` : la PAC coupe
  elle-même le chauffage par temps doux).
- Sur PAC, le mode ECS vient du mode que la PAC applique (`0x7B73`) : en Connect
  passif sans attendre une écriture de la box, en Connect actif y compris après un
  changement sur la façade de la PAC, sauf dans les 10 minutes qui suivent un envoi
  du module.
- Sur PAC, plus de valeurs en double : le ballon (`0x7B79`, un seul par PAC) donne la
  température ECS, y compris en Connect passif ; la consigne d'eau de la zone 1 est
  sa consigne de départ. Le tampon et sa consigne restent des valeurs de la PAC,
  communes à toutes les zones : le départ et la consigne de départ de chaque zone
  viennent du bloc d'informations, comme sur chaudière. La température de départ
  de la PAC vient de `0x7B78`.
- Sur PAC, la température extérieure vient du bloc Information (`0x7AC3`), aussi en Connect
  passif.
- Sur PAC, température de retour du condenseur (`0x7B7D`) et puissance thermique
  calculée (débit × écart départ-retour). Le tableau de bord n'affiche plus de COP
  tiré des compteurs du jour : l'électricité comptée par la PAC sous-estime la
  consommation réelle.
- Sur PAC, durées du jour : marche du compresseur (`0x7BB7`, par dizaines de minutes) et
  production ECS (`0x7BB9`).
- Sur PAC en Connect actif, l'état et la zone 1 sont lus à un intervalle réglable
  dans les paramètres (150 s par défaut, de 60 à 600 s), hors des créneaux des
  satellites.
- Sur PAC, le portail parle de « PAC » et remplace les tuiles gaz (corps de chauffe,
  fumées, puissances, consommations) par l'état du compresseur, du circulateur et de
  l'ECS, les températures et consignes, le fonctionnement et les énergies du jour
  avec le COP du jour ; l'écran affiche une page PAC (tampon, ballon ECS,
  compresseur). Rien ne change sur chaudière.
- Sur PAC, le portail ne montre en commun que ce qui vaut pour toute la PAC ; chaque
  zone activée (1, 2 ou 3) garde dans sa carte son départ et sa consigne de départ,
  et la carte de la zone 1 reçoit en plus la demande de chauffe et les départs mini
  et maxi lus dans la PAC, quand ils sont connus.

- Kit VisioLed (F3AA41558, `0x83`) : récupération passive du NetworkID et
  observation du satellite physique. Si la réponse du kit manque, la requête
  longue fournit l’ambiance, la consigne et le mode du satellite
  ([#101](https://github.com/FreedomNX/OpenFrisio/issues/101)).
- L’écriture courte d’un seul mot par un satellite physique fournit
  l’ambiance sur les équipements `0x80`, `0x83` et `0x84`.

### Corrections

- Commandes de zone du Connect actif : ciblage des ouvertures de réveil satellite
  (`02:12,5`, `04:36,5`, `07:00,5`, `09:24,5`) avec recalage fin borné à `±2 s`
  sur le statut périodique validé de la zone 1 préservé après la resynchronisation
  `0xA029`, salve initiale réduite à cinq trames espacées de `1 000 ms`
  (`[-1,5 s ; +3,1 s)`), élargissement progressif à 10 puis 20 trames uniquement
  après un réveil sans confirmation, replanification en cas de saut d'horloge, et
  garde de `120 ms` de silence après toute réception valide.
- Horloge du Connect : resynchronisation passive sans émission sur les réponses
  `0xA029` aux satellites physiques, validation de la longueur et de la date BCD
  des réponses passives avant persistance NVS, et rattrapage coopératif `0xA02B`
  espacé (incluant le repli `0x80`/`0x84` et la relance de la lecture de version
  après indisponibilité initiale ou changement d'appareil) lorsque l'heure manque
  ou n'a plus été rafraîchie.
- Commandes de zone du Connect actif : journalisation en une ligne de chaque
  commande confirmée (phase sur l'horloge synchronisée, délai en ms depuis le
  statut du satellite, délai d'accusé et satellite ayant répondu) et arrêt
  immédiat de la salve dès un accusé satellite `0xFE` valide même avant le
  premier échange périodique.
- Avant un redémarrage volontaire (enregistrement des paramètres, redémarrage
  depuis le portail ou mise à jour OTA), le module publie « offline » puis ferme
  sa session MQTT. Si le broker reçoit la déconnexion, il annule la dernière
  volonté de cette session et évite ainsi de rendre les entités Home Assistant
  indisponibles après la reconnexion, notamment si l'identifiant client a changé.
  La fermeture est disponible dès que ce firmware est en service. Elle peut
  être contournée par le redémarrage de secours si la boucle principale est bloquée.
- Sur PAC, le Connect actif vérifie la version avant de lire les blocs
  `0x7B70`, `0x7B8C` et `0x7BA8`, validés sur les firmwares `36.xx`.
  Sur `30.xx`, le mode ECS reprend le format gaz à `0xA0FC` (`00A8` = Stop),
  avec conservation des bits de trame à l'écriture.
- Sur PAC `30.xx`, le capteur « Température tampon » utilise le champ CDC
  (`0x7AC5`) du bloc Information.
- Sur PAC `30.xx`, Home Assistant retire les entités des blocs mémoire étendus.
  Le tableau de bord masque aussi ces mesures. Les entités communes, la
  température du tampon et la demande de chauffe Z1 restent disponibles.
- La température ECS est indisponible lorsque le ballon renvoie `0x270F`
  (999,9 °C), comme pour `0x04F6` (127 °C).
- Lorsque la chaudière renvoie zéro pour les fumées, Home Assistant et le portail
  indiquent que la température des fumées n’est pas renseignée
  ([#94](https://github.com/FreedomNX/OpenFrisio/issues/94)).
- Pompe à chaleur : « Production ECS » ne s'affiche plus pendant le chauffage. Elle
  vient maintenant de la sortie eau chaude de la PAC (`0x7B71`, bit `0x04`) ou de
  la consigne de départ au-dessus du départ maxi ; le bit 3 de `0x7B70`, levé
  15 à 20 minutes en chauffage ballon arrêté, n'est pas l'eau chaude.

- Sur pompe à chaleur, « Température tampon » lit la sonde que la PAC appelle
  ainsi (`0x7B78`) ; `0x7B75` est le départ vers les radiateurs, déjà publié par
  la zone 1. L'entité « Température départ PAC », qui doublait le tampon, est
  retirée de Home Assistant. La pression d'eau est publiée sur PAC comme sur
  chaudière, depuis le même champ du bloc Information (`0x7ACE`) ; `0x7BAE` ne la
  contient pas.
- Sur pompe à chaleur, la production ECS est aussi reconnue quand le chauffage est
  arrêté : la PAC laisse alors le bit 3 de `0x7B70` à 0 ; la consigne de départ
  (`0x7B7B`) au-dessus du départ maxi la signale.
- Les entités Home Assistant deviennent indisponibles lorsque la passerelle perd
  sa connexion MQTT, puis redeviennent disponibles à sa reconnexion
  ([#88](https://github.com/FreedomNX/OpenFrisio/pull/88)).
- La page de programmation ignore une lecture automatique partie avant un
  enregistrement : elle ne remet plus l'ancienne semaine à l'écran et ne fait plus
  refuser l'enregistrement suivant
  ([#89](https://github.com/FreedomNX/OpenFrisio/pull/89)).

### Changements

- Rapport cyclique d'émission à `868,96 MHz` (`868,7–869,2 MHz`) : suivi
  persistant du temps d'émission sur 61 tranches d'une minute cadencées par
  `millis()` (`<= 3,6 s` sur toute heure continue, `0,1 %`), réserve de
  `1,2 s/h` préservée hors salves de commandes de zone, réduction des réessais
  de lecture face à une machine silencieuse, et propagation immédiate des refus
  sans interrompre l'écoute active.
- Puissance d'émission radio à `868,96 MHz` (`868,7–869,2 MHz`) : configuration
  explicite de la puissance TX (`+10 dBm` sans PA externe sur V3, V4 standard
  `USE_NONE_PA` et LilyGo ; `0 dBm` devant le FEM KCT8103L de la Heltec V4.3 ou
  `USE_GC1109_PA`, dont le gain net avec atténuateur d'entrée est d'environ
  `11–13 dB`, visant `~+13 dBm` sous `25 mW PAR`, soit une baisse d'environ
  `10 dB` sur V4.3 par rapport au réglage par défaut précédent) et blocage de
  l'émission si la configuration TX échoue.
- Après un mot de passe OTA refusé, les mises à jour réseau sont ignorées pendant
  30 s : chaque essai faux bloquait le portail, MQTT et la radio environ une seconde
  ([#90](https://github.com/FreedomNX/OpenFrisio/pull/90)).

## 26.11.24.1425 — 2026-11-24

### Corrections

- Les outils mémoire n'utilisent plus l'identité de la box Connect passive ni celle
  d'un satellite Z1 physique ; l'émission brute au nom du Connect passif est refusée
  ([#77](https://github.com/FreedomNX/OpenFrisio/pull/77)).

### Changements

- Historique des versions consultable directement dans le changelog du dépôt,
  sans paragraphe d'explication en tête de fichier.

## 26.11.24.1222 — 2026-11-24

### Ajouts

- Changelog rédigé dans le dépôt et repris automatiquement dans les releases GitHub.

### Corrections

- Un refus radio `0x83` destiné à un autre échange n'interrompt plus la réception
  attendue ([#87](https://github.com/FreedomNX/OpenFrisio/pull/87)).
- Documentation du premier flash USB, des associations depuis le portail et des
  modes actif/passif ([#81](https://github.com/FreedomNX/OpenFrisio/issues/81)).
- Clarification de la programmation des satellites virtuels et mise à jour des
  commandes de test et du dépannage.

### Changements

- Publication automatique après validation de `main` : l'historique versionné est
  joint à la release, sans préparation manuelle ni écriture du robot sur `main`.
- Détection commune des paquets radio en attente, pour préserver les mêmes gardes
  avant les émissions, l'affichage et les écritures d'historique
  ([#86](https://github.com/FreedomNX/OpenFrisio/pull/86)).
