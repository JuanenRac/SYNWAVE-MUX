<!-- =============================================================================
SYNWAVE-MUX
Copyright (C) JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
GPL-3.0-or-later - see LICENSE
============================================================================= -->

<p align="center">
  <img src="images/SYNWAVE_BANNER.svg" alt="SYNWAVE-MUX banner" width="100%">
</p>

# SYNWAVE-MUX

<p align="center">
  <a href="README.md">English</a> |
  <a href="README_spa.md">Español</a> |
  <a href="README_deu.md">Deutsch</a> |
  <b>Français</b> |
  <a href="README_ita.md">Italiano</a> |
  <a href="README_jpn.md">日本語</a> |
  <a href="README_zho.md">简体中文</a> |
  <a href="README_por.md">Português</a>
</p>

**Multiplexage selon la norme de diffusion, pour la FM et le DAB.**

<p align="center">
  <img src="https://img.shields.io/badge/License-GPL%203.0--or--later-D90429.svg" alt="GPL-3.0-or-later">
  <img src="https://img.shields.io/badge/Language-C%2B%2B20-5E656E.svg" alt="Language: C++20">
  <img src="https://img.shields.io/badge/Version-0.1.2-D90429.svg" alt="Version: 0.1.2">
  <img src="https://img.shields.io/badge/Maturity-scaffolding-0B0B0D.svg" alt="Maturity: scaffolding">
</p>

---

**État réel:** Ce dépôt en est à ses débuts. Seul ce qui est indiqué ci-dessous est implémenté, et rien n'a fonctionné sur du matériel SYNWAVE réel.

---

## 📋 En un coup d'œil

| | |
|---|---|
| Version | `0.1.2` |
| Maturité | Phase initiale |
| Technologies | C++20 |
| Cible | Linux sur le module de calcul |
| Licence | GPL-3.0-or-later |
| Tests | 38 (`ctest`) |

## 📡 De quoi il s'agit

Multiplexage selon la norme de diffusion, pour la FM et le DAB.

SYNWAVE est un projet d'émetteur-excitateur numérique FM (87-108 MHz) et DAB (174-230 MHz) avec une sortie RF bas niveau pour amplificateurs externes. Ce sont des objectifs de conception, non des mesures.

## 🧩 Architecture

<p align="center">
  <img src="images/architecture.svg" alt="Architecture" width="100%">
</p>

Il reçoit les trames de SYNWAVE-ENCODER. SYNWAVE-MUX produit le composite FM et les données RDS ; l'OFDM du DAB doit être généré dans le FPGA, pas sur le module de calcul.

### Périmètre de la première étape de laboratoire

FM seulement, une porteuse, pas d'amplificateur de puissance. SYNWAVE-MUX construit le composite FM (MPX) et les données RDS ; SYNWAVE-ENCODER ne fait que préparer l'audio et la signalisation des services. Tout tourne sur une machine hôte avec des signaux synthétiques ; rien n'a encore tourné sur du matériel SYNWAVE.

### Modèle du composite

`MpxEncoder` produit un échantillon de composite par paire d'échantillons gauche/droite : la somme mono, le signal différence à 38 kHz, la pilote à 19 kHz (environ 9 %) et le RDS à 57 kHz (trois fois la pilote, donc verrouillé sur elle). Un échantillon de composite de 1,0 correspond à l'excursion de référence (75 kHz au plus). `rds.hpp` contient le codage des blocs RDS, le planificateur de groupes et un décodeur utilisé par les tests. Tous les réglages viennent d'un texte de configuration, voir `docs/examples/mux.conf`.

### Moteur de signal FM

`synwave-signal-fm` transforme un fichier WAV en blocs de 5 ms de composite FM : un rééchantillonneur asynchrone qui suit l'horloge de la source, la préaccentuation, une limite à 15 kHz, le pilote et le RDS. Les blocs traversent une zone de mémoire partagée vers un FPGA **simulé** à horloge virtuelle et aboutissent dans un fichier marqué comme simulé. Le processeur multibande de SYNWAVE-ENCODER peut être inséré dans la chaîne (`audio_processor`, désactivé par défaut). Rien n'est émis ; voir `docs/RUNNING.md`.

### Entrée EDI

`include/synwave/edi.hpp` est le modèle d'un multiplex DAB+ arrivant en EDI depuis un encodeur ou un multiplexeur externe, afin que SYNWAVE puisse émettre et surveiller un multiplex dont l'audio a été codé ailleurs. Le lecteur est strict : une trame qui n'est pas exactement ce que permettent les réglages est rejetée avec un motif nommé (`Error`), et rien n'est réparé.

- Couche AF : la synchro `AF`, la longueur de la charge, le numéro de séquence, l'octet de version (indicateur de CRC, majeure, mineure) et le type de charge `T` (paquet TAG), suivis d'un CRC-16 (polynôme 0x1021, valeur initiale 0xFFFF, résultat inversé) sur tout ce qui précède. La longueur doit correspondre exactement aux octets reçus ; un CRC absent est rejeté tant que `require_crc` est activé.
- Éléments TAG : un nom de quatre caractères, une longueur en bits (un nombre entier d'octets) et la valeur. Le premier doit être l'élément de protocole `*ptr` (`DETI`), au plus un élément `deti` est admis, les éléments de sous-canal `est<n>` (n de 1 à `max_sub_channels`) ne doivent pas se répéter, le remplissage `*dmy` est admis et tout autre nom est rejeté sauf si `allow_unknown_tags` est activé. Des limites sur la taille de la charge et le nombre d'éléments empêchent une trame de grossir sans borne.
- `StreamReader` vérifie aussi que les numéros de séquence se suivent modulo 65536 (`strict_sequence`) ; un trou coûte un rejet.
- `include/synwave/edi_synth.hpp` génère des trames synthétiques (valides à partir de quelques paramètres, et les briques pour les casser d'une façon choisie) et un générateur aléatoire à graine pour les tests de type fuzz.
- Toutes les limites viennent d'un texte de configuration, voir `docs/examples/edi.conf`.

L'élément DETI suit l'ETSI TS 102 693 (figure 6) : indicateurs et compteur de trames (FCTH modulo 20, FCT modulo 250), STAT, MID, FP, MNSC, puis l'horodatage facultatif (8 octets), le FIC (96 octets, 128 en mode III, selon MID) et RFUD (3 octets). Les éléments facultatifs `info`, `nasc` et `frpd` sont acceptés et non utilisés. Rien de tout cela n'a vu de source EDI réelle ni tourné sur du matériel SYNWAVE. Aucun codec audio n'intervient : l'audio arrive déjà codé.

### Canal d'information rapide (FIC)

`include/synwave/fic.hpp` fabrique le FIC d'un ensemble DAB en modes de transmission I à IV à partir d'une liste de sous-canaux et de services (ETSI EN 300 401) : 30 octets de FIG et un CRC dans chaque FIB, trois FIB toutes les 24 ms. `Carousel::next` donne les 96 octets du CIF suivant : FIG 0/0 en tête d'un sur quatre, l'intégralité des FIG 0/1 et 0/2 toutes les 96 ms, et les labels (FIG 1/0 et FIG 1/1) dans la place restante, chacun au moins une fois par seconde. Audio en mode flux avec protection égale contre les erreurs des jeux A et B ou, pour l'audio DAB, protection inégale (`include/synwave/uep.hpp`, tableaux 8 et 15), et identifiants de service sur 16 bits. Les composantes en paquets avec des identifiants de service sur 32 bits, le chaînage de services, les informations de fréquence et les libellés étendus (FIG 2) sont aussi signalés (`docs/SIGNALLING.md`) ; les paquets eux-mêmes ne sont pas produits ici. La date et l'heure, le pays, la langue, le type de programme, les annonces et la signalisation du diaporama sont facultatifs (voir `docs/RUNNING.md`). Il produit des octets sur une machine hôte.

### Multiplex et sorties ETI et EDI

`include/synwave/multiplex.hpp` réunit le FIC et le canal de service principal : toutes les 24 ms, `Multiplexer::next` donne une trame logique avec les 96 octets de FIC et, pour chaque sous-canal, les débit binaire fois 3 octets suivants des données qui y ont été poussées (en DAB+, les supertrames de l'encodeur). Un sous-canal sans trame complète envoie des zéros et compte un sous-remplissage ; sa file est limitée. `write_eti_ni` écrit la trame en ETI(NI) (ETSI ETS 300 799) : mot de synchronisation, caractérisation de trame, caractérisation des flux, CRC d'en-tête, flux principal et son CRC, complétée à 6144 octets, avec un horodatage lorsque la trame a une heure. `read_eti_ni` vérifie tout cela et sert aux tests.

`include/synwave/edi_out.hpp` écrit la même trame en paquet AF avec un élément DETI et un élément `est<n>` par flux (ETSI TS 102 693), accepté par le lecteur d'entrée EDI. Les quatre modes de transmission sont écrits ; l'horodatage n'a pas été essayé dans un réseau à fréquence unique.

### Couche PFT et UDP

`include/synwave/pft.hpp` découpe un paquet AF en fragments PFT (ETSI TS 102 821, article 7), avec un CRC d'en-tête et des adresses de transport facultatives, et les réassemble dans n'importe quel ordre avec une mémoire bornée. Avec la FEC, le paquet est protégé par Reed-Solomon RS(255,207) (`rs.hpp`, erreurs et effacements) et entrelacé entre les fragments, si bien que jusqu'à 5 fragments de chaque paquet peuvent être perdus, ou quelques octets erronés. Un paquet n'est livré que si sa longueur AF et son CRC sont justes.

`include/synwave/udp.hpp` envoie les datagrammes en UDP sur IPv4. **L'envoi est désactivé par défaut** (`udp_enabled`) ; les réglages sont dans `docs/examples/edi_out.conf`. Essayé sur l'adresse de bouclage uniquement : rien n'a été échangé avec un autre équipement EDI.

### Entrées et sorties réseau

`synwave-muxd` reçoit un sous-canal d'un encodeur qui publie en **ZeroMQ**, comme ODR-AudioEnc (DAB+ et DAB), ou en EDI sur TCP ou UDP. Le même EDI peut aller vers **16 destinations supplémentaires** (UDP avec sa propre protection PFT et Reed-Solomon, ou TCP), chacune avec son interrupteur. Avec `watch_multiplex`, un changement de libellés et d'informations de service est pris **sans arrêt** ; un changement d'organisation est refusé. Le service de la chaîne reçoit ces réglages et le multiplex par le même fichier d'application, les essaie et revient en arrière s'ils ne fonctionnent pas. Tout est désactivé d'origine ; les entrées n'ont ni authentification ni chiffrement.

### Stations en streaming

`synwave_stations.py` fait un multiplex DAB+ à partir de radios en streaming, avec ETI et EDI en sorties, codé par ODR-AudioEnc ou par une commande à vous. Chaque station choisit son mode des canaux (stéréo, mono ou stéréo paramétrique en DAB+ ; stéréo, stéréo jointe, double mono ou mono en DAB) ou est alimentée par un encodeur externe. La stéréo paramétrique n'est utilisée que si elle est choisie. C'est un logiciel sur un ordinateur : rien n'est émis et aucun récepteur n'a été essayé. Voir `docs/STATIONS.md`.

## 🔧 Ce qui existe aujourd'hui

Une vérification de la fréquence prévue par rapport aux bandes cibles FM et DAB, le modèle du signal composite FM et le générateur RDS de base, le lecteur d'entrée EDI, le générateur du FIC DAB, un multiplexeur avec sorties ETI et EDI, la couche PFT, le texte de configuration du multiplex et un modèle de référence du codage de canal et de l'OFDM, en C++, avec des tests sur ordinateur. Un service relie le multiplexeur aux sources par fichier ou réseau, avec horodatage et informations de service facultatives. Le multiplexeur signale les composantes en paquets, le chaînage de services et les informations de fréquence ; il ne produit pas les paquets eux-mêmes. Rien n'a été échangé avec d'autres équipements. L'EDI peut aussi passer par deux chemins réseau, réunis à l'entrée, avec statistiques de pertes et injection de fautes pour les tests ; essayé seulement sur ordinateur et par l'adresse de bouclage. Un réseau à fréquence unique et la perte de la référence de temps sont aussi simulés, sur ordinateur seulement ; rien n'est émis. Les services DAB peuvent aussi utiliser une protection inégale contre les erreurs ou le jeu B de la protection égale. Un relais (`synwave-ediforward`) renvoie par UDP et TCP un flux EDI reçu, et un moteur de signal FM écrit des blocs de composite pour un FPGA simulé. Toute sortie réseau est désactivée par défaut. Le service de la chaîne peut aussi coder un son réel (d'un fichier, d'un flux web, d'une carte son, AES67 ou RTP) avec les encodeurs de SYNWAVE-ENCODER, et dispose d'un installateur pour Debian ; aucune source n'est active si elle n'est pas écrite. Rien n'est émis.

Les stations en continu sont nivelées par un niveleur de volume léger propre au projet (loudnorm de ffmpeg reste en option), et l'écriture d'ETI et d'EDI dans des fichiers est désactivée d'origine ; les sorties en direct par TCP et UDP restent.

## 📊 État du projet

| Élément | État |
|---|---|
| Structure, tests et CI | 🟡 |
| Fonctions | 🟡 |
| Validation sur matériel réel | 🔴 |

🟡 commencé, 💡 prévu, 🔴 non fait.

## 📂 Structure du dépôt

```text
SYNWAVE-MUX/
├── .github/
│       # Flux de travail et modèles
├── docs/
│       # Documentation et sources des figures
├── images/
│       # Bannière, icône et figures
├── include/
│       # En-têtes publics
├── tests/
│       # Tests
├── tools/
│       # Outils et validateur du dépôt
├── README.md, README_deu.md, README_fra.md, README_ita.md
│   README_jpn.md, README_por.md, README_spa.md, README_zho.md
│       # Ce document en huit langues
├── CODE_OF_CONDUCT.md, CONTRIBUTING.md, SECURITY.md
│   SUPPORT.md
│       # Contribution, conduite, sécurité et assistance
├── .gitattributes, .gitignore
│       # Réglages Git
├── CMakeLists.txt
│       # Configuration de compilation
├── build-test.bat, build-test.sh, build.bat, build.sh
│   test.bat, test.sh
│       # Lanceurs de compilation, test et exécution
├── CHANGELOG.md
│       # Historique des changements
├── LICENSE
│       # Texte de la licence
└── synwave.project.json
        # Manifeste du projet
```

<p align="center">
  <img src="images/repository-structure.svg" alt="Structure du dépôt" width="100%">
</p>

## 🚀 Prise en main

Vérifiez le dépôt, puis compilez et testez. Les compilations s'exécutent aussi sur GitHub Actions.

```bash
python tools/synwave_ci_validate.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

## 🛡️ Sécurité

Rien n'émet par défaut. L'armement est distinct de la configuration, l'inhibition RF matérielle indépendante a le dernier mot, et une valeur périmée ou absente est inconnue, jamais valide. Émettre exige une autorisation dans la plupart des pays.

## 🔗 Dépôts liés

**SYNWAVE** est composé de dépôts indépendants. Chacun a sa version, ses tests et son README ; voici toute la famille :

* **[SYNWAVE-CORE](https://github.com/JuanenRac/SYNWAVE-CORE)** - Le modèle commun de SYNWAVE : les contrats et définitions sur lesquels reposent les autres dépôts.
* **[SYNWAVE-DOCS](https://github.com/JuanenRac/SYNWAVE-DOCS)** - La documentation publique de SYNWAVE et les outils qui dessinent la marque et écrivent les README de tous les dépôts.
* **[SYNWAVE-SERVER](https://github.com/JuanenRac/SYNWAVE-SERVER)** - Le serveur de SYNWAVE : le point unique auquel les clients s'adressent pour l'API, l'état et l'orchestration.
* **[SYNWAVE-STUDIO](https://github.com/JuanenRac/SYNWAVE-STUDIO)** - L'application web pour configurer et exploiter SYNWAVE depuis un ordinateur.
* **[SYNWAVE-HMI](https://github.com/JuanenRac/SYNWAVE-HMI)** - La console locale de l'équipement, sur un écran tactile ESP32-P4.
* **[SYNWAVE-ANDROID](https://github.com/JuanenRac/SYNWAVE-ANDROID)** - L'application Android pour superviser et piloter SYNWAVE depuis un téléphone ou une tablette.
* **[SYNWAVE-IOS](https://github.com/JuanenRac/SYNWAVE-IOS)** - L'application iPhone pour superviser et piloter SYNWAVE, portage de l'application Android.
* **[SYNWAVE-WATCH-ANDROID](https://github.com/JuanenRac/SYNWAVE-WATCH-ANDROID)** - L'application Wear OS pour les alertes et un bref résumé de l'état au poignet.
* **[SYNWAVE-MEDIA](https://github.com/JuanenRac/SYNWAVE-MEDIA)** - Acquisition des médias : sources, tampons, rééchantillonnage et métadonnées avant l'encodage.
* **[SYNWAVE-ENCODER](https://github.com/JuanenRac/SYNWAVE-ENCODER)** - Les moteurs d'encodage de SYNWAVE, développés par le projet.
* **SYNWAVE-MUX** (ce dépôt) - Multiplexage selon la norme de diffusion, pour la FM et le DAB.
* **[SYNWAVE-BROADCAST](https://github.com/JuanenRac/SYNWAVE-BROADCAST)** - Planification et coordination des services diffusés : profils, continuité et bascule.
* **[SYNWAVE-CONTROL](https://github.com/JuanenRac/SYNWAVE-CONTROL)** - La frontière entre les services et le matériel : abstraction, pilotes et supervision.
* **[SYNWAVE-FPGA](https://github.com/JuanenRac/SYNWAVE-FPGA)** - La conception FPGA : la partie temps réel du trajet du signal et ses protections matérielles.
* **[SYNWAVE-RF](https://github.com/JuanenRac/SYNWAVE-RF)** - Contrôle RF : profils, autorisation d'émettre, données d'étalonnage et télémétrie.
* **[SYNWAVE-RF-ANALYZER](https://github.com/JuanenRac/SYNWAVE-RF-ANALYZER)** - Acquisition et mesure sur un échantillon couplé du signal de sortie.
* **[SYNWAVE-HARDWARE](https://github.com/JuanenRac/SYNWAVE-HARDWARE)** - Les fichiers de conception de la carte porteuse : convertisseurs, horloges, RF bas niveau et verrouillage.
* **[SYNWAVE-PA](https://github.com/JuanenRac/SYNWAVE-PA)** - La conception d'étages de puissance FM et DAB séparés, avec filtres et refroidissement.
* **[SYNWAVE-POWER](https://github.com/JuanenRac/SYNWAVE-POWER)** - La conception des alimentations, de la distribution continue, des protections et de l'ordre de mise sous tension.
* **[SYNWAVE-FIRMWARE](https://github.com/JuanenRac/SYNWAVE-FIRMWARE)** - Le micrologiciel des contrôleurs des modules : étages de puissance, alimentations et superviseur auxiliaire.
* **[SYNWAVE-OS](https://github.com/JuanenRac/SYNWAVE-OS)** - L'image Linux du module de calcul, avec ses services, ses mises à jour et sa récupération.
* **[SYNWAVE-INFRA](https://github.com/JuanenRac/SYNWAVE-INFRA)** - Livraison : empaquetage, signature, listes de composants, déploiement et retour arrière.
* **[SYNWAVE-TOOLS](https://github.com/JuanenRac/SYNWAVE-TOOLS)** - Outils de développement : validateurs, diagnostic, analyse de journaux et aides de laboratoire.
* **[SYNWAVE-TEST](https://github.com/JuanenRac/SYNWAVE-TEST)** - Simulateurs, vecteurs de conformité et bancs d'essai pour tout l'écosystème.
* **[SYNWAVE-SDK](https://github.com/JuanenRac/SYNWAVE-SDK)** - Bibliothèques clientes pour les programmes qui utilisent l'API publique de SYNWAVE.
* **[SYNWAVE-UPDATER](https://github.com/JuanenRac/SYNWAVE-UPDATER)** - Trouve, installe et met à jour les dépôts SYNWAVE sur un ordinateur, un projet à la fois, en ligne de commande ou dans une fenêtre en huit langues.

## 👤 Auteur

**JuanenRac (Electro Hobby 3D)** · electrohobby3d@gmail.com

## 📄 Licence

Voir [LICENSE](LICENSE) (GPL-3.0-or-later).
