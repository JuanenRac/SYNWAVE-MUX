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
  <b>English</b> |
  <a href="README_spa.md">Español</a> |
  <a href="README_deu.md">Deutsch</a> |
  <a href="README_fra.md">Français</a> |
  <a href="README_ita.md">Italiano</a> |
  <a href="README_jpn.md">日本語</a> |
  <a href="README_zho.md">简体中文</a> |
  <a href="README_por.md">Português</a>
</p>

**Multiplexing per broadcast standard, for FM and DAB.**

<p align="center">
  <img src="https://img.shields.io/badge/License-GPL%203.0--or--later-D90429.svg" alt="GPL-3.0-or-later">
  <img src="https://img.shields.io/badge/Language-C%2B%2B20-5E656E.svg" alt="Language: C++20">
  <img src="https://img.shields.io/badge/Version-0.1.2-D90429.svg" alt="Version: 0.1.2">
  <img src="https://img.shields.io/badge/Maturity-scaffolding-0B0B0D.svg" alt="Maturity: scaffolding">
</p>

---

**Honest status:** This repository is at an early stage. Only what is listed below is implemented, and nothing has run on real SYNWAVE hardware.

---

## 📋 At a glance

| | |
|---|---|
| Version | `0.1.2` |
| Maturity | Scaffolding |
| Stack | C++20 |
| Target | Linux on the compute module |
| License | GPL-3.0-or-later |
| Tests | 38 (`ctest`) |

## 📡 What it is

Multiplexing per broadcast standard, for FM and DAB.

SYNWAVE is a digital FM (87-108 MHz) and DAB (174-230 MHz) transmitter and exciter project with a low-level RF output for external power amplifiers. These are design targets, not measured figures.

## 🧩 Architecture

<p align="center">
  <img src="images/architecture.svg" alt="Architecture" width="100%">
</p>

It takes frames from SYNWAVE-ENCODER. SYNWAVE-MUX makes the FM composite and the RDS data; the OFDM of DAB is to be generated in the FPGA, not on the compute module.

### Scope of the first laboratory step

FM only, one carrier, no power amplifier. SYNWAVE-MUX builds the FM composite (MPX) and the RDS data; SYNWAVE-ENCODER only prepares audio and service signalling. Everything runs on a host with synthetic signals; nothing has run on SYNWAVE hardware.

### Composite model

`MpxEncoder` makes one composite sample per left/right sample pair: the mono sum, the 38 kHz difference signal, the 19 kHz pilot (about 9 %) and RDS on 57 kHz (three times the pilot, so locked to it). A composite sample of 1.0 stands for the reference deviation (75 kHz at most). `rds.hpp` holds the RDS block coding, the group scheduler and a decoder used by the tests. All settings come from a configuration text, see `docs/examples/mux.conf`.

### FM signal engine

`synwave-signal-fm` turns a WAV file into blocks of 5 ms of FM composite: an asynchronous resampler that follows the clock of the source, pre-emphasis, a 15 kHz limit, the pilot and RDS. The blocks cross a shared memory area to a **simulated** FPGA on a virtual clock and end in a file marked as simulated. The multiband processor of SYNWAVE-ENCODER can be put in the path (`audio_processor`, off by default). Nothing is transmitted; see `docs/RUNNING.md`.

### EDI input

`include/synwave/edi.hpp` is the model of a DAB+ multiplex arriving as EDI from an external encoder or multiplexer, so that SYNWAVE can transmit and monitor a multiplex whose audio was coded elsewhere. The reader is strict: a frame that is not exactly what the settings allow is rejected with a named reason (`Error`), and nothing is repaired.

- AF layer: the `AF` sync, payload length, sequence number, version byte (CRC flag, major, minor) and payload type `T` (TAG packet), followed by a CRC-16 (polynomial 0x1021, initial value 0xFFFF, inverted result) over everything before it. The length must match the bytes received exactly; a missing CRC is rejected while `require_crc` is on.
- TAG items: a four-character name, a length in bits (a whole number of bytes) and the value. The first item must be the protocol item `*ptr` (`DETI`), at most one `deti` item is allowed, sub-channel items `est<n>` (n from 1 to `max_sub_channels`) must not repeat, `*dmy` padding is allowed and any other name is rejected unless `allow_unknown_tags` is on. Limits on the payload size and the number of items keep a frame from growing without bound.
- `StreamReader` also checks that sequence numbers follow each other modulo 65536 (`strict_sequence`); one gap costs one rejection.
- `include/synwave/edi_synth.hpp` generates synthetic frames (valid ones from a few parameters, and the building blocks to break them in a chosen way) and a seeded random generator for the fuzz-style tests.
- All limits come from a configuration text, see `docs/examples/edi.conf`.

The DETI item follows ETSI TS 102 693 (figure 6): flags and frame count (FCTH modulo 20, FCT modulo 250), STAT, MID, FP, MNSC, then the optional time stamp (8 bytes), FIC (96 bytes, 128 in mode III, as MID says) and RFUD (3 bytes). The optional items `info`, `nasc` and `frpd` are accepted and not used. Nothing here has seen a real EDI source or run on SYNWAVE hardware. No audio codec is involved: the audio arrives already coded.

### Fast Information Channel

`include/synwave/fic.hpp` makes the FIC of a DAB ensemble in transmission modes I to IV from a list of sub-channels and services (ETSI EN 300 401): 30 bytes of FIGs and a CRC in each FIB, three FIBs for each 24 ms. `Carousel::next` gives the 96 bytes of the next CIF: FIG 0/0 first in every fourth one, the whole of FIG 0/1 and FIG 0/2 in every 96 ms, and the labels (FIG 1/0 and FIG 1/1) in the room that is left, each at least once a second. Audio in stream mode only, with equal error protection of sets A and B or, for DAB audio, unequal error protection (`include/synwave/uep.hpp`, tables 8 and 15), and 16-bit service identifiers. Packet components with 32-bit service identifiers, service linking, frequency information and extended labels (FIG 2) are signalled too (`docs/SIGNALLING.md`); the packets themselves are not made here. Date and time, country, language, programme type, announcements and slideshow signalling are optional (see `docs/RUNNING.md`). It makes bytes on a host.

### Multiplex, ETI and EDI output

`include/synwave/multiplex.hpp` joins the FIC with the main service channel: every 24 ms `Multiplexer::next` gives one logical frame with the 96 bytes of FIC and, for each sub-channel, the next bit rate times 3 bytes of the data pushed into it (for DAB+, the super frames of the encoder). A sub-channel without a whole frame sends zeros and counts an underrun; its queue is limited. `write_eti_ni` writes the frame as ETI(NI) (ETSI ETS 300 799): sync word, frame characterisation, stream characterisation, header CRC, main stream and its CRC, padded to 6144 bytes, with a time stamp when the frame has a time. `read_eti_ni` checks all of that and is used by the tests.

`include/synwave/edi_out.hpp` writes the same frame as an AF packet with a DETI item and one `est<n>` item for each stream (ETSI TS 102 693), which the EDI input reader accepts. All four transmission modes are written; the time stamps have not been tried in a single-frequency network.

### PFT layer and UDP

`include/synwave/pft.hpp` cuts an AF packet into PFT fragments (ETSI TS 102 821 clause 7), with a header CRC and optional transport addresses, and puts them back together in any order with bounded memory. With FEC the packet is protected with Reed-Solomon RS(255,207) (`rs.hpp`, errors and erasures) and interleaved across the fragments, so that up to 5 fragments of each packet may be lost, or some bytes may be wrong. A packet is delivered only when its AF length and CRC are right.

`include/synwave/udp.hpp` sends the datagrams over IPv4 UDP. **Sending is off by default** (`udp_enabled`); the settings are in `docs/examples/edi_out.conf`. It has been exercised on the loopback address only: nothing has been exchanged with other EDI equipment.

### Network inputs and outputs

`synwave-muxd` takes a sub-channel from an encoder that publishes over **ZeroMQ**, as ODR-AudioEnc does (DAB+ and DAB), or as EDI over TCP or UDP. The same EDI can go to up to **16 further destinations** (UDP with its own PFT and Reed-Solomon protection, or TCP), each with its own switch. With `watch_multiplex` a change of labels and service information is taken **without stopping**; a change of the organisation is refused. The chain service takes these settings and the multiplex from the same apply file, tries them and goes back when they do not run. Everything is off as shipped; the inputs have no authentication or encryption.

### Streaming stations

`synwave_stations.py` makes one DAB+ multiplex of internet radio streams, with ETI and EDI as outputs, encoded by ODR-AudioEnc or by a command of your own. Each station chooses its channel mode (stereo, mono or parametric stereo in DAB+; stereo, joint stereo, dual mono or mono in DAB) or is fed by an external encoder. Parametric stereo is only used when chosen. It is software on a computer: nothing is transmitted and no receiver has been tried. See `docs/STATIONS.md`.

## 🔧 What is here today

A check of the planned frequency against the FM and DAB target bands, the FM composite model and the basic RDS generator, the EDI input reader, the DAB FIC generator, a multiplexer with ETI and EDI output, the PFT layer, the configuration text of the multiplex and a reference model of the channel coding and OFDM, in C++, with host tests. A service connects the multiplexer to sources by file or network, with time stamps and optional service information. The multiplexer signals packet components, service linking and frequency information; it does not make the packets themselves. Nothing has been exchanged with other equipment. EDI can also go over two network paths, joined at the input, with loss statistics and fault injection for the tests; tried on the host and over the loopback address only. A single frequency network and the loss of the time reference are simulated too, on a host only; nothing is emitted. DAB services can also use unequal error protection or set B of equal error protection. A forwarder (`synwave-ediforward`) sends a received EDI stream on over UDP and TCP, and an FM signal engine writes blocks of composite for a simulated FPGA. Every network output is off by default. The chain service can also code real audio (from a file, a web stream, a sound card, AES67 or RTP) with the encoders of SYNWAVE-ENCODER, and has an installer for Debian; no source is on unless written. Nothing is transmitted.

Streaming stations are levelled by a light loudness leveller of the project (loudnorm of ffmpeg stays as an option), and writing ETI and EDI to files is off as shipped; the live outputs over TCP and UDP stay.

## 📊 Project status

| Item | State |
|---|---|
| Structure, tests and CI | 🟡 |
| Features | 🟡 |
| Validation on real hardware | 🔴 |

🟡 started, 💡 planned, 🔴 not done.

## 📂 Repository structure

```text
SYNWAVE-MUX/
├── .github/
│       # Workflows and templates
├── docs/
│       # Documentation and figure sources
├── images/
│       # Banner, icon and figures
├── include/
│       # Public headers
├── tests/
│       # Tests
├── tools/
│       # Repository tools and validator
├── README.md, README_deu.md, README_fra.md, README_ita.md
│   README_jpn.md, README_por.md, README_spa.md, README_zho.md
│       # This document in eight languages
├── CODE_OF_CONDUCT.md, CONTRIBUTING.md, SECURITY.md
│   SUPPORT.md
│       # Contribution, conduct, security and support
├── .gitattributes, .gitignore
│       # Git settings
├── CMakeLists.txt
│       # Build configuration
├── build-test.bat, build-test.sh, build.bat, build.sh
│   test.bat, test.sh
│       # Build, test and run launchers
├── CHANGELOG.md
│       # Change history
├── LICENSE
│       # License text
└── synwave.project.json
        # Project manifest
```

<p align="center">
  <img src="images/repository-structure.svg" alt="Repository structure" width="100%">
</p>

## 🚀 Getting started

Check the repository, then build and test it. Builds also run in GitHub Actions.

```bash
python tools/synwave_ci_validate.py
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --config Debug
ctest --test-dir build -C Debug --output-on-failure
```

## 🛡️ Safety

Nothing transmits by default. Arming is separate from configuring, the independent hardware RF inhibit has the last word, and a stale or missing value is unknown, never good. Transmitting requires a licence in most countries.

## 🔗 Related repositories

**SYNWAVE** is made of independent repositories. Each one has its own version, its own tests and its own README; this is the whole family:

* **[SYNWAVE-CORE](https://github.com/JuanenRac/SYNWAVE-CORE)** - The shared model of SYNWAVE: the contracts and definitions the other repositories build on.
* **[SYNWAVE-DOCS](https://github.com/JuanenRac/SYNWAVE-DOCS)** - The public documentation of SYNWAVE and the tools that draw the brand and write the README files of every repository.
* **[SYNWAVE-SERVER](https://github.com/JuanenRac/SYNWAVE-SERVER)** - The server of SYNWAVE: the single point that clients talk to for API, state and orchestration.
* **[SYNWAVE-STUDIO](https://github.com/JuanenRac/SYNWAVE-STUDIO)** - The web application to configure and operate SYNWAVE from a computer.
* **[SYNWAVE-HMI](https://github.com/JuanenRac/SYNWAVE-HMI)** - The local console of the equipment, on an ESP32-P4 touch display.
* **[SYNWAVE-ANDROID](https://github.com/JuanenRac/SYNWAVE-ANDROID)** - The Android application to supervise and control SYNWAVE from a phone or tablet.
* **[SYNWAVE-IOS](https://github.com/JuanenRac/SYNWAVE-IOS)** - The iPhone application to supervise and control SYNWAVE, a port of the Android one.
* **[SYNWAVE-WATCH-ANDROID](https://github.com/JuanenRac/SYNWAVE-WATCH-ANDROID)** - The Wear OS application for alerts and a short status summary on the wrist.
* **[SYNWAVE-MEDIA](https://github.com/JuanenRac/SYNWAVE-MEDIA)** - Media ingest: sources, buffers, resampling and metadata before encoding.
* **[SYNWAVE-ENCODER](https://github.com/JuanenRac/SYNWAVE-ENCODER)** - The encoding engines of SYNWAVE, developed by the project.
* **SYNWAVE-MUX** (this repository) - Multiplexing per broadcast standard, for FM and DAB.
* **[SYNWAVE-BROADCAST](https://github.com/JuanenRac/SYNWAVE-BROADCAST)** - Scheduling and coordination of the services on air: profiles, continuity and failover.
* **[SYNWAVE-CONTROL](https://github.com/JuanenRac/SYNWAVE-CONTROL)** - The boundary between the services and the hardware: abstraction, drivers and supervision.
* **[SYNWAVE-FPGA](https://github.com/JuanenRac/SYNWAVE-FPGA)** - The FPGA design: the real-time part of the signal path and its hardware guards.
* **[SYNWAVE-RF](https://github.com/JuanenRac/SYNWAVE-RF)** - RF control: profiles, permission to transmit, calibration data and telemetry.
* **[SYNWAVE-RF-ANALYZER](https://github.com/JuanenRac/SYNWAVE-RF-ANALYZER)** - Acquisition and measurement on a coupled sample of the output signal.
* **[SYNWAVE-HARDWARE](https://github.com/JuanenRac/SYNWAVE-HARDWARE)** - The design files of the carrier board: converters, clocks, low-level RF and interlock.
* **[SYNWAVE-PA](https://github.com/JuanenRac/SYNWAVE-PA)** - The design of separate FM and DAB power amplifier stages with their filters and cooling.
* **[SYNWAVE-POWER](https://github.com/JuanenRac/SYNWAVE-POWER)** - The design of the power supplies, DC distribution, protections and power-up order.
* **[SYNWAVE-FIRMWARE](https://github.com/JuanenRac/SYNWAVE-FIRMWARE)** - The firmware of the controllers inside the modules: amplifier pallets, supplies and auxiliary supervisor.
* **[SYNWAVE-OS](https://github.com/JuanenRac/SYNWAVE-OS)** - The Linux image of the compute module, with its services, updates and recovery.
* **[SYNWAVE-INFRA](https://github.com/JuanenRac/SYNWAVE-INFRA)** - Delivery: packaging, signing, component lists, deployment and rollback.
* **[SYNWAVE-TOOLS](https://github.com/JuanenRac/SYNWAVE-TOOLS)** - Developer tools: validators, diagnostics, log analysis and laboratory helpers.
* **[SYNWAVE-TEST](https://github.com/JuanenRac/SYNWAVE-TEST)** - Simulators, conformance vectors and test benches for the whole ecosystem.
* **[SYNWAVE-SDK](https://github.com/JuanenRac/SYNWAVE-SDK)** - Client libraries for programs that use the public API of SYNWAVE.
* **[SYNWAVE-UPDATER](https://github.com/JuanenRac/SYNWAVE-UPDATER)** - Finds, installs and updates the SYNWAVE repositories on a computer, one project at a time, from the command line or a window in eight languages.

## 👤 Author

**JuanenRac (Electro Hobby 3D)** · electrohobby3d@gmail.com

## 📄 License

See [LICENSE](LICENSE) (GPL-3.0-or-later).
