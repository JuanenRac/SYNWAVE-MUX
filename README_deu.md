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
  <img src="https://img.shields.io/badge/Version-0.1.2-D90429.svg" alt="Version: 0.1.2">
  <img src="https://img.shields.io/badge/Maturity-functional-0B0B0D.svg" alt="Maturity: functional">
</p>

---

**Ehrlicher Stand:** Dieses Repository ist in einer frühen Phase. Umgesetzt ist nur, was unten aufgeführt ist, und nichts lief auf echter SYNWAVE-Hardware.

---

## 📋 Auf einen Blick

| | |
|---|---|
| Version | `0.1.2` |
| Reifegrad | Funktionsfähig |
| Technik | C++20 |
| Ziel | Linux auf dem Rechenmodul |
| Lizenz | GPL-3.0-or-later |
| Tests | 38 (`ctest`) |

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

### FM-Signalmaschine

`synwave-signal-fm` macht aus einer WAV-Datei Blöcke von 5 ms FM-Composite: ein asynchroner Resampler, der dem Takt der Quelle folgt, Preemphasis, eine Grenze bei 15 kHz, der Pilotton und RDS. Die Blöcke gehen über einen gemeinsamen Speicherbereich an eine **simulierte** FPGA mit virtueller Uhr und landen in einer als simuliert gekennzeichneten Datei. Der Multiband-Prozessor von SYNWAVE-ENCODER lässt sich in den Pfad einfügen (`audio_processor`, ab Werk aus). Es wird nichts gesendet; siehe `docs/RUNNING.md`.

### EDI-Eingang

`include/synwave/edi.hpp` ist das Modell eines DAB+-Multiplex, das als EDI von einem externen Encoder oder Multiplexer eintrifft, damit SYNWAVE ein Multiplex senden und überwachen kann, dessen Audio anderswo codiert wurde. Der Leser ist streng: Ein Frame, der nicht genau dem entspricht, was die Einstellungen erlauben, wird mit einem benannten Grund (`Error`) abgelehnt, und nichts wird repariert.

- AF-Schicht: die `AF`-Synchronisation, Nutzdatenlänge, Sequenznummer, Versionsbyte (CRC-Flag, Haupt-, Nebenversion) und Nutzdatentyp `T` (TAG-Paket), gefolgt von einer CRC-16 (Polynom 0x1021, Startwert 0xFFFF, invertiertes Ergebnis) über alles Vorangehende. Die Länge muss genau zu den empfangenen Bytes passen; eine fehlende CRC wird abgelehnt, solange `require_crc` eingeschaltet ist.
- TAG-Elemente: ein vierstelliger Name, eine Länge in Bit (eine ganze Zahl von Bytes) und der Wert. Das erste Element muss das Protokollelement `*ptr` (`DETI`) sein, höchstens ein `deti`-Element ist erlaubt, Subkanal-Elemente `est<n>` (n von 1 bis `max_sub_channels`) dürfen sich nicht wiederholen, `*dmy`-Füllung ist erlaubt und jeder andere Name wird abgelehnt, außer `allow_unknown_tags` ist eingeschaltet. Grenzen für Nutzdatengröße und Elementanzahl verhindern, dass ein Frame unbegrenzt wächst.
- `StreamReader` prüft außerdem, dass Sequenznummern modulo 65536 aufeinander folgen (`strict_sequence`); eine Lücke kostet eine Ablehnung.
- `include/synwave/edi_synth.hpp` erzeugt synthetische Frames (gültige aus wenigen Parametern und die Bausteine, um sie gezielt zu zerstören) und einen Zufallsgenerator mit Startwert für die Fuzz-artigen Tests.
- Alle Grenzen kommen aus einem Konfigurationstext, siehe `docs/examples/edi.conf`.

Das DETI-Element folgt ETSI TS 102 693 (Bild 6): Flags und Framezähler (FCTH modulo 20, FCT modulo 250), STAT, MID, FP, MNSC, dann der optionale Zeitstempel (8 Bytes), der FIC (96 Bytes, 128 in Modus III, wie MID angibt) und RFUD (3 Bytes). Die optionalen Elemente `info`, `nasc` und `frpd` werden angenommen und nicht verwendet. Nichts davon hat eine echte EDI-Quelle gesehen oder ist auf SYNWAVE-Hardware gelaufen. Es ist kein Audio-Codec beteiligt: Das Audio kommt bereits codiert an.

### Fast Information Channel (FIC)

`include/synwave/fic.hpp` erzeugt den FIC eines DAB-Ensembles in den Übertragungsmodi I bis IV aus einer Liste von Subkanälen und Diensten (ETSI EN 300 401): 30 Bytes FIGs und eine CRC je FIB, drei FIBs je 24 ms. `Carousel::next` liefert die 96 Bytes des nächsten CIF: FIG 0/0 zuerst in jedem vierten, FIG 0/1 und FIG 0/2 vollständig alle 96 ms und die Labels (FIG 1/0 und FIG 1/1) im verbleibenden Platz, jedes mindestens einmal pro Sekunde. Nur Audio im Stream-Modus mit gleichem Fehlerschutz der Sätze A und B oder, für DAB-Audio, ungleichem Fehlerschutz (`include/synwave/uep.hpp`, Tabellen 8 und 15) und 16-Bit-Dienstkennungen. Auch Paketkomponenten mit 32-Bit-Dienstkennungen, Dienstverlinkung, Frequenzinformationen und erweiterte Labels (FIG 2) werden signalisiert (`docs/SIGNALLING.md`); die Pakete selbst werden hier nicht erzeugt. Datum und Uhrzeit, Land, Sprache, Programmtyp, Ansagen und die Slideshow-Signalisierung sind optional (siehe `docs/RUNNING.md`). Er erzeugt Bytes auf einem Host.

### Multiplex sowie ETI- und EDI-Ausgang

`include/synwave/multiplex.hpp` verbindet den FIC mit dem Hauptdienstkanal: alle 24 ms liefert `Multiplexer::next` einen logischen Frame mit den 96 Bytes FIC und je Subkanal den nächsten Bitrate mal 3 Bytes der hineingeschobenen Daten (bei DAB+ die Superframes des Encoders). Ein Subkanal ohne vollständigen Frame sendet Nullen und zählt einen Unterlauf; seine Warteschlange ist begrenzt. `write_eti_ni` schreibt den Frame als ETI(NI) (ETSI ETS 300 799): Synchronwort, Frame-Charakterisierung, Stream-Charakterisierung, Kopf-CRC, Hauptstrom und dessen CRC, auf 6144 Bytes aufgefüllt, mit Zeitstempel, wenn der Frame eine Zeit hat. `read_eti_ni` prüft all das und wird von den Tests benutzt.

`include/synwave/edi_out.hpp` schreibt denselben Frame als AF-Paket mit einem DETI-Element und je Strom einem Element `est<n>` (ETSI TS 102 693), das der EDI-Eingangsleser annimmt. Alle vier Übertragungsmodi werden geschrieben; die Zeitstempel wurden nicht in einem Gleichwellennetz erprobt.

### PFT-Schicht und UDP

`include/synwave/pft.hpp` zerlegt ein AF-Paket in PFT-Fragmente (ETSI TS 102 821, Abschnitt 7), mit Kopf-CRC und optionalen Transportadressen, und setzt sie in beliebiger Reihenfolge mit begrenztem Speicher wieder zusammen. Mit FEC wird das Paket mit Reed-Solomon RS(255,207) geschützt (`rs.hpp`, Fehler und Auslöschungen) und über die Fragmente verschachtelt, sodass bis zu 5 Fragmente jedes Pakets verloren gehen oder einige Bytes falsch sein dürfen. Ein Paket wird nur ausgeliefert, wenn AF-Länge und CRC stimmen.

`include/synwave/udp.hpp` sendet die Datagramme über IPv4-UDP. **Das Senden ist standardmäßig aus** (`udp_enabled`); die Einstellungen stehen in `docs/examples/edi_out.conf`. Erprobt nur über die Loopback-Adresse: Mit anderen EDI-Geräten wurde nichts ausgetauscht.

### Netzeingänge und -ausgänge

`synwave-muxd` übernimmt einen Subkanal von einem Encoder, der über **ZeroMQ** sendet wie ODR-AudioEnc (DAB+ und DAB), oder als EDI über TCP oder UDP. Dasselbe EDI kann an bis zu **16 weitere Ziele** gehen (UDP mit eigenem PFT- und Reed-Solomon-Schutz oder TCP), jedes mit eigenem Schalter. Mit `watch_multiplex` wird eine Änderung von Namen und Dienstinformationen **ohne Unterbrechung** übernommen; eine Änderung der Organisation wird abgelehnt. Der Kettendienst nimmt diese Einstellungen und den Multiplex über dieselbe Anwendungsdatei an, erprobt sie und kehrt zurück, wenn sie nicht laufen. Alles ist ab Werk aus; die Eingänge haben weder Anmeldung noch Verschlüsselung.

### Streaming-Sender

`synwave_stations.py` macht aus Internetradio-Streams einen DAB+-Multiplex mit ETI und EDI als Ausgängen, codiert von ODR-AudioEnc oder einem eigenen Befehl. Jeder Sender wählt seinen Kanalmodus (Stereo, Mono oder parametrisches Stereo bei DAB+; Stereo, Joint Stereo, Zweikanalton oder Mono bei DAB) oder wird von einem externen Encoder gespeist. Parametrisches Stereo wird nur verwendet, wenn es gewählt wird. Es ist Software auf einem Rechner: Es wird nichts gesendet, und kein Empfänger wurde erprobt. Siehe `docs/STATIONS.md`.

## 🔧 Was heute vorhanden ist

Eine Prüfung der geplanten Frequenz gegen die Zielbänder für FM und DAB, das FM-Multiplexsignalmodell und der einfache RDS-Generator, der EDI-Eingangsleser, der DAB-FIC-Generator, ein Multiplexer mit ETI- und EDI-Ausgang, die PFT-Schicht, die Konfigurationsdatei des Multiplex und ein Referenzmodell von Kanalcodierung und OFDM, in C++, mit Tests auf dem Rechner. Ein Dienst verbindet den Multiplexer über Dateien oder Netzwerk mit den Quellen, mit Zeitstempeln und optionaler Service-Information. Der Multiplexer signalisiert Paketkomponenten, Dienstverlinkung und Frequenzinformationen; die Pakete selbst erzeugt er nicht. Mit anderen Geräten wurde nichts ausgetauscht. EDI kann außerdem über zwei Netzwerkwege laufen, die am Eingang zusammengeführt werden, mit Verluststatistik und Fehlereinspeisung für die Tests; nur auf dem Rechner und über die Loopback-Adresse erprobt. Auch ein Gleichwellennetz und der Verlust der Zeitreferenz werden simuliert, nur auf dem Rechner; es wird nichts gesendet. DAB-Dienste können auch ungleichen Fehlerschutz oder Satz B des gleichen Fehlerschutzes nutzen. Ein Weiterleiter (`synwave-ediforward`) sendet einen empfangenen EDI-Strom über UDP und TCP weiter, und eine FM-Signalmaschine schreibt Blöcke des Multiplexsignals für ein simuliertes FPGA. Jeder Netzwerkausgang ist standardmäßig aus. Der Kettendienst kann außerdem echtes Audio (aus einer Datei, einem Web-Stream, einer Soundkarte, AES67 oder RTP) mit den Encodern von SYNWAVE-ENCODER codieren und hat ein Installationsskript für Debian; ohne Eintrag ist keine Quelle aktiv. Es wird nichts gesendet.

Streaming-Sender werden von einem eigenen, sparsamen Lautheitsregler ausgeglichen (loudnorm von ffmpeg bleibt als Option), und das Schreiben von ETI und EDI in Dateien ist ab Werk aus; die Live-Ausgänge über TCP und UDP bleiben.

## 📊 Projektstatus

| Punkt | Stand |
|---|---|
| Struktur, Tests und CI | 🟡 |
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
* **[SYNWAVE-IOS](https://github.com/JuanenRac/SYNWAVE-IOS)** - Die iPhone-App, um SYNWAVE zu überwachen und zu steuern, eine Portierung der Android-App.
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
