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
  <b>Deutsch</b> |
  <a href="README_fra.md">Français</a> |
  <a href="README_ita.md">Italiano</a> |
  <a href="README_jpn.md">日本語</a> |
  <a href="README_zho.md">简体中文</a> |
  <a href="README_por.md">Português</a>
</p>

**Multiplexing je nach Rundfunkstandard, für FM und DAB.**

<p align="center">
  <img src="https://img.shields.io/badge/License-GPL%203.0--or--later-D90429.svg" alt="GPL-3.0-or-later">
  <img src="https://img.shields.io/badge/Language-C%2B%2B20-5E656E.svg" alt="Language: C++20">
  <img src="https://img.shields.io/badge/Version-0.0.2-D90429.svg" alt="Version: 0.0.2">
  <img src="https://img.shields.io/badge/Maturity-scaffolding-0B0B0D.svg" alt="Maturity: scaffolding">
</p>

---

**Ehrlicher Stand:** Dieses Repository ist ein Grundgerüst. Umgesetzt ist nur, was unten aufgeführt ist, und nichts lief auf echter SYNWAVE-Hardware.

---

## 📋 Auf einen Blick

| | |
|---|---|
| Version | `0.0.2` |
| Reifegrad | Grundgerüst |
| Technik | C++20 |
| Ziel | Linux auf dem Rechenmodul |
| Lizenz | GPL-3.0-or-later |

## 📡 Worum es geht

Multiplexing je nach Rundfunkstandard, für FM und DAB.

SYNWAVE ist ein Projekt für einen digitalen FM- (87-108 MHz) und DAB-Sender und -Steuersender (174-230 MHz) mit HF-Kleinsignalausgang für externe Verstärker. Es sind Entwurfsziele, keine Messwerte.

## 🧩 Architektur

<p align="center">
  <img src="images/architecture.svg" alt="Architektur" width="100%">
</p>

Es übernimmt Frames von SYNWAVE-ENCODER. SYNWAVE-MUX erzeugt das FM-Composite und die RDS-Daten; das OFDM von DAB soll im FPGA erzeugt werden, nicht auf dem Rechenmodul.

### Umfang des ersten Laborschritts

Nur FM, ein Träger, kein Leistungsverstärker. SYNWAVE-MUX erzeugt das FM-Composite (MPX) und die RDS-Daten; SYNWAVE-ENCODER bereitet nur Audio und Dienstsignalisierung auf. Alles läuft auf einem Host mit synthetischen Signalen; auf SYNWAVE-Hardware ist noch nichts gelaufen.

### Composite-Modell

`MpxEncoder` erzeugt pro Paar aus linkem und rechtem Sample ein Composite-Sample: die Mono-Summe, das 38-kHz-Differenzsignal, den 19-kHz-Pilotton (etwa 9 %) und RDS auf 57 kHz (das Dreifache des Pilottons, also an ihn gekoppelt). Ein Composite-Sample von 1,0 steht für den Referenzhub (höchstens 75 kHz). `rds.hpp` enthält die RDS-Blockcodierung, den Gruppenplaner und einen Decoder, den die Tests benutzen. Alle Einstellungen kommen aus einem Konfigurationstext, siehe `docs/examples/mux.conf`.

### EDI-Eingang

`include/synwave/edi.hpp` ist das Modell eines DAB+-Multiplex, das als EDI von einem externen Encoder oder Multiplexer eintrifft, damit SYNWAVE ein Multiplex senden und überwachen kann, dessen Audio anderswo codiert wurde. Der Leser ist streng: Ein Frame, der nicht genau dem entspricht, was die Einstellungen erlauben, wird mit einem benannten Grund (`Error`) abgelehnt, und nichts wird repariert.

- AF-Schicht: die `AF`-Synchronisation, Nutzdatenlänge, Sequenznummer, Versionsbyte (CRC-Flag, Haupt-, Nebenversion) und Nutzdatentyp `T` (TAG-Paket), gefolgt von einer CRC-16 (Polynom 0x1021, Startwert 0xFFFF, invertiertes Ergebnis) über alles Vorangehende. Die Länge muss genau zu den empfangenen Bytes passen; eine fehlende CRC wird abgelehnt, solange `require_crc` eingeschaltet ist.
- TAG-Elemente: ein vierstelliger Name, eine Länge in Bit (eine ganze Zahl von Bytes) und der Wert. Das erste Element muss das Protokollelement `*ptr` (`DETI`) sein, höchstens ein `deti`-Element ist erlaubt, Subkanal-Elemente `est<n>` (n von 1 bis `max_sub_channels`) dürfen sich nicht wiederholen, `*dmy`-Füllung ist erlaubt und jeder andere Name wird abgelehnt, außer `allow_unknown_tags` ist eingeschaltet. Grenzen für Nutzdatengröße und Elementanzahl verhindern, dass ein Frame unbegrenzt wächst.
- `StreamReader` prüft außerdem, dass Sequenznummern modulo 65536 aufeinander folgen (`strict_sequence`); eine Lücke kostet eine Ablehnung.
- `include/synwave/edi_synth.hpp` erzeugt synthetische Frames (gültige aus wenigen Parametern und die Bausteine, um sie gezielt zu zerstören) und einen Zufallsgenerator mit Startwert für die Fuzz-artigen Tests.
- Alle Grenzen kommen aus einem Konfigurationstext, siehe `docs/examples/edi.conf`.

Der Aufbau der DETI- und Subkanal-Elemente ist das Modell des Projekts und muss vor dem Einsatz mit einem echten Datenstrom gegen den veröffentlichten Standard geprüft werden. Nichts davon hat eine echte EDI-Quelle gesehen oder ist auf SYNWAVE-Hardware gelaufen. Es ist kein Audio-Codec beteiligt: Das Audio kommt bereits codiert an.

## 🔧 Was heute vorhanden ist

Eine Prüfung der geplanten Frequenz gegen die FM- und DAB-Zielbänder, das FM-Composite-Modell und der einfache RDS-Generator und der EDI-Eingangsleser in C++, mit Host-Tests. Es gibt noch keinen DAB-Multiplexer und keine Verbindung zu den anderen Stufen.

## 📊 Projektstatus

| Punkt | Stand |
|---|---|
| Grundgerüst, Tests und CI | 🟡 |
| Funktionen | 🟡 |
| Prüfung auf echter Hardware | 🔴 |

🟡 begonnen, 💡 geplant, 🔴 nicht erfolgt.

## 📂 Aufbau des Repositorys

```text
SYNWAVE-MUX/
├── .github/
│       # Workflows und Vorlagen
├── docs/
│       # Dokumentation und Grafikquellen
├── images/
│       # Banner, Symbol und Grafiken
├── include/
│       # Öffentliche Header
├── tests/
│       # Tests
├── tools/
│       # Werkzeuge und Prüfskript
├── README.md, README_deu.md, README_fra.md, README_ita.md
│   README_jpn.md, README_por.md, README_spa.md, README_zho.md
│       # Dieses Dokument in acht Sprachen
├── CODE_OF_CONDUCT.md, CONTRIBUTING.md, SECURITY.md
│   SUPPORT.md
│       # Mitarbeit, Verhalten, Sicherheit und Support
├── .gitattributes, .gitignore
│       # Git-Einstellungen
├── CMakeLists.txt
│       # Build-Konfiguration
├── build-test.bat, build-test.sh, build.bat, build.sh
│   test.bat, test.sh
│       # Startskripte für Bauen, Testen und Ausführen
├── CHANGELOG.md
│       # Änderungsverlauf
├── LICENSE
│       # Lizenztext
└── synwave.project.json
        # Projektmanifest
```

<p align="center">
  <img src="images/repository-structure.svg" alt="Aufbau des Repositorys" width="100%">
</p>

## 🚀 Erste Schritte

Prüfen Sie das Repository, dann bauen und testen Sie es. Builds laufen auch in GitHub Actions.

```bash
python tools/synwave_ci_validate.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

## 🛡️ Sicherheit

Standardmäßig wird nichts gesendet. Scharfschalten ist vom Konfigurieren getrennt, die unabhängige Hardware-HF-Sperre hat das letzte Wort, und ein veralteter oder fehlender Wert ist unbekannt, nie gültig. Senden erfordert in den meisten Ländern eine Lizenz.

## 🔗 Verwandte Repositorys

**SYNWAVE** besteht aus unabhängigen Repositorys. Jedes hat seine eigene Version, eigene Tests und ein eigenes README; das ist die ganze Familie:

* **[SYNWAVE-CORE](https://github.com/JuanenRac/SYNWAVE-CORE)** - Das gemeinsame Modell von SYNWAVE: die Verträge und Definitionen, auf denen die anderen Repositorys aufbauen.
* **[SYNWAVE-DOCS](https://github.com/JuanenRac/SYNWAVE-DOCS)** - Die öffentliche Dokumentation von SYNWAVE und die Werkzeuge, die die Marke zeichnen und die README-Dateien aller Repositorys schreiben.
* **[SYNWAVE-SERVER](https://github.com/JuanenRac/SYNWAVE-SERVER)** - Der Server von SYNWAVE: der einzige Ansprechpunkt der Clients für API, Zustand und Orchestrierung.
* **[SYNWAVE-STUDIO](https://github.com/JuanenRac/SYNWAVE-STUDIO)** - Die Webanwendung, um SYNWAVE von einem Computer aus zu konfigurieren und zu bedienen.
* **[SYNWAVE-HMI](https://github.com/JuanenRac/SYNWAVE-HMI)** - Die lokale Bedienkonsole des Geräts auf einem ESP32-P4-Touchdisplay.
* **[SYNWAVE-ANDROID](https://github.com/JuanenRac/SYNWAVE-ANDROID)** - Die Android-App, um SYNWAVE vom Telefon oder Tablet aus zu überwachen und zu steuern.
* **[SYNWAVE-WATCH-ANDROID](https://github.com/JuanenRac/SYNWAVE-WATCH-ANDROID)** - Die Wear-OS-App für Warnungen und eine kurze Statusübersicht am Handgelenk.
* **[SYNWAVE-MEDIA](https://github.com/JuanenRac/SYNWAVE-MEDIA)** - Medieneingang: Quellen, Puffer, Resampling und Metadaten vor der Codierung.
* **[SYNWAVE-ENCODER](https://github.com/JuanenRac/SYNWAVE-ENCODER)** - Die projekteigenen Codierungs-Engines von SYNWAVE.
* **SYNWAVE-MUX** (dieses Repository) - Multiplexing je nach Rundfunkstandard, für FM und DAB.
* **[SYNWAVE-BROADCAST](https://github.com/JuanenRac/SYNWAVE-BROADCAST)** - Planung und Koordination der ausgestrahlten Dienste: Profile, Kontinuität und Ausfallumschaltung.
* **[SYNWAVE-CONTROL](https://github.com/JuanenRac/SYNWAVE-CONTROL)** - Die Grenze zwischen Diensten und Hardware: Abstraktion, Treiber und Überwachung.
* **[SYNWAVE-FPGA](https://github.com/JuanenRac/SYNWAVE-FPGA)** - Das FPGA-Design: der Echtzeitteil des Signalwegs und seine Schutzlogik.
* **[SYNWAVE-RF](https://github.com/JuanenRac/SYNWAVE-RF)** - HF-Steuerung: Profile, Sendefreigabe, Kalibrierdaten und Telemetrie.
* **[SYNWAVE-RF-ANALYZER](https://github.com/JuanenRac/SYNWAVE-RF-ANALYZER)** - Erfassung und Messung an einer ausgekoppelten Probe des Ausgangssignals.
* **[SYNWAVE-HARDWARE](https://github.com/JuanenRac/SYNWAVE-HARDWARE)** - Die Entwurfsdateien der Trägerplatine: Wandler, Takte, HF-Kleinsignal und Verriegelung.
* **[SYNWAVE-PA](https://github.com/JuanenRac/SYNWAVE-PA)** - Der Entwurf getrennter FM- und DAB-Endstufen mit Filtern und Kühlung.
* **[SYNWAVE-POWER](https://github.com/JuanenRac/SYNWAVE-POWER)** - Der Entwurf von Stromversorgung, Gleichstromverteilung, Schutz und Einschaltreihenfolge.
* **[SYNWAVE-FIRMWARE](https://github.com/JuanenRac/SYNWAVE-FIRMWARE)** - Die Firmware der Controller in den Modulen: Endstufenpaletten, Netzteile und Hilfsüberwachung.
* **[SYNWAVE-OS](https://github.com/JuanenRac/SYNWAVE-OS)** - Das Linux-Abbild des Rechenmoduls mit Diensten, Aktualisierung und Wiederherstellung.
* **[SYNWAVE-INFRA](https://github.com/JuanenRac/SYNWAVE-INFRA)** - Auslieferung: Paketierung, Signierung, Komponentenlisten, Bereitstellung und Rücknahme.
* **[SYNWAVE-TOOLS](https://github.com/JuanenRac/SYNWAVE-TOOLS)** - Entwicklerwerkzeuge: Prüfer, Diagnose, Protokollanalyse und Laborhilfen.
* **[SYNWAVE-TEST](https://github.com/JuanenRac/SYNWAVE-TEST)** - Simulatoren, Konformitätsvektoren und Prüfstände für das gesamte Ökosystem.
* **[SYNWAVE-SDK](https://github.com/JuanenRac/SYNWAVE-SDK)** - Client-Bibliotheken für Programme, die die öffentliche API von SYNWAVE nutzen.
* **[SYNWAVE-UPDATER](https://github.com/JuanenRac/SYNWAVE-UPDATER)** - Findet, installiert und aktualisiert die SYNWAVE-Repositorys auf einem Rechner, Projekt für Projekt, per Kommandozeile oder in einem Fenster in acht Sprachen.

## 👤 Autor

**JuanenRac (Electro Hobby 3D)** · electrohobby3d@gmail.com

## 📄 Lizenz

Siehe [LICENSE](LICENSE) (GPL-3.0-or-later).
