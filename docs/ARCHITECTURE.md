# SYNWAVE-MUX architecture

Multiplexing per broadcast standard, for FM and DAB.

It takes frames from SYNWAVE-ENCODER. SYNWAVE-MUX makes the FM composite and the RDS data; the OFDM of DAB is to be generated in the FPGA, not on the compute module.

Flow: SYNWAVE-ENCODER (frames) -> SYNWAVE-MUX (DAB and FM plans) -> Modulation (FPGA stage).

## Scope of the first laboratory step

FM only, one carrier, no power amplifier. SYNWAVE-MUX builds the FM composite (MPX) and the RDS data; SYNWAVE-ENCODER only prepares audio and service signalling. Everything runs on a host with synthetic signals; nothing has run on SYNWAVE hardware.

## Composite model

`MpxEncoder` makes one composite sample per left/right sample pair: the mono sum, the 38 kHz difference signal, the 19 kHz pilot (about 9 %) and RDS on 57 kHz (three times the pilot, so locked to it). A composite sample of 1.0 stands for the reference deviation (75 kHz at most). `rds.hpp` holds the RDS block coding, the group scheduler and a decoder used by the tests. All settings come from a configuration text, see `docs/examples/mux.conf`.

## FM signal engine

`synwave-signal-fm` turns a WAV file into blocks of 5 ms of FM composite: an asynchronous resampler that follows the clock of the source, pre-emphasis, a 15 kHz limit, the pilot and RDS. The blocks cross a shared memory area to a **simulated** FPGA on a virtual clock and end in a file marked as simulated. The multiband processor of SYNWAVE-ENCODER is not connected. Nothing is transmitted; see `docs/RUNNING.md`.

## EDI input

`include/synwave/edi.hpp` is the model of a DAB+ multiplex arriving as EDI from an external encoder or multiplexer, so that SYNWAVE can transmit and monitor a multiplex whose audio was coded elsewhere. The reader is strict: a frame that is not exactly what the settings allow is rejected with a named reason (`Error`), and nothing is repaired.

- AF layer: the `AF` sync, payload length, sequence number, version byte (CRC flag, major, minor) and payload type `T` (TAG packet), followed by a CRC-16 (polynomial 0x1021, initial value 0xFFFF, inverted result) over everything before it. The length must match the bytes received exactly; a missing CRC is rejected while `require_crc` is on.
- TAG items: a four-character name, a length in bits (a whole number of bytes) and the value. The first item must be the protocol item `*ptr` (`DETI`), at most one `deti` item is allowed, sub-channel items `est<n>` (n from 1 to `max_sub_channels`) must not repeat, `*dmy` padding is allowed and any other name is rejected unless `allow_unknown_tags` is on. Limits on the payload size and the number of items keep a frame from growing without bound.
- `StreamReader` also checks that sequence numbers follow each other modulo 65536 (`strict_sequence`); one gap costs one rejection.
- `include/synwave/edi_synth.hpp` generates synthetic frames (valid ones from a few parameters, and the building blocks to break them in a chosen way) and a seeded random generator for the fuzz-style tests.
- All limits come from a configuration text, see `docs/examples/edi.conf`.

The DETI item follows ETSI TS 102 693 (figure 6): flags and frame count (FCTH modulo 20, FCT modulo 250), STAT, MID, FP, MNSC, then the optional time stamp (8 bytes), FIC (96 bytes, 128 in mode III, as MID says) and RFUD (3 bytes). The optional items `info`, `nasc` and `frpd` are accepted and not used. The EDI source it has been tried against is software (ODR-DabMux), and nothing here has run on SYNWAVE hardware. No audio codec is involved: the audio arrives already coded.

## Fast Information Channel

`include/synwave/fic.hpp` makes the FIC of a DAB ensemble in transmission mode I from a list of sub-channels and services (ETSI EN 300 401): 30 bytes of FIGs and a CRC in each FIB, three FIBs for each 24 ms. `Carousel::next` gives the 96 bytes of the next CIF: FIG 0/0 first in every fourth one, the whole of FIG 0/1 and FIG 0/2 in every 96 ms, and the labels (FIG 1/0 and FIG 1/1) in the room that is left, each at least once a second. Audio in stream mode only, with equal error protection of sets A and B or, for DAB audio, unequal error protection (`include/synwave/uep.hpp`, tables 8 and 15), and 16-bit service identifiers. Packet components with 32-bit service identifiers, service linking, frequency information and extended labels (FIG 2) are signalled too (`docs/SIGNALLING.md`); `include/synwave/packet.hpp` makes their packets from data groups. Date and time, country, language, programme type, announcements and slideshow signalling are optional (see `docs/RUNNING.md`). It makes bytes on a host.

## Multiplex, ETI and EDI output

`include/synwave/multiplex.hpp` joins the FIC with the main service channel: every 24 ms `Multiplexer::next` gives one logical frame with the 96 bytes of FIC and, for each sub-channel, the next bit rate times 3 bytes of the data pushed into it (for DAB+, the super frames of the encoder). A sub-channel without a whole frame sends zeros and counts an underrun; its queue is limited. `write_eti_ni` writes the frame as ETI(NI) (ETSI ETS 300 799): sync word, frame characterisation, stream characterisation, header CRC, main stream and its CRC, padded to 6144 bytes, with a time stamp when the frame has a time. `read_eti_ni` checks all of that and is used by the tests.

`include/synwave/edi_out.hpp` writes the same frame as an AF packet with a DETI item and one `est<n>` item for each stream (ETSI TS 102 693), which the EDI input reader accepts. Mode I only; the time stamps have not been tried in a single-frequency network.

## PFT layer and UDP

`include/synwave/pft.hpp` cuts an AF packet into PFT fragments (ETSI TS 102 821 clause 7), with a header CRC and optional transport addresses, and puts them back together in any order with bounded memory. With FEC the packet is protected with Reed-Solomon RS(255,207) (`rs.hpp`, errors and erasures) and interleaved across the fragments, so that up to 5 fragments of each packet may be lost, or some bytes may be wrong. A packet is delivered only when its AF length and CRC are right.

`include/synwave/udp.hpp` sends the datagrams over IPv4 UDP. **Sending is off by default** (`udp_enabled`); the settings are in `docs/examples/edi_out.conf`. It has been exercised on the loopback address only: nothing has been exchanged with other EDI equipment.

## Network inputs and outputs

`synwave-muxd` takes a sub-channel from an encoder that publishes over **ZeroMQ**, as ODR-AudioEnc does (DAB+ and DAB), or as EDI over TCP or UDP. The same EDI can go to up to **16 further destinations** (UDP with its own PFT and Reed-Solomon protection, or TCP), each with its own switch. With `watch_multiplex` a change of labels and service information is taken **without stopping**; with `reconfiguration` a change of the organisation is announced in FIG 0/0 and made without stopping too. A remote control over TCP, packet mode data with its FEC (`packet.hpp`) and transmission modes I to IV are in the same service. The chain service takes these settings and the multiplex from the same apply file, tries them and goes back when they do not run. Everything is off as shipped; the inputs have no authentication or encryption.

## Streaming stations

`synwave_stations.py` makes one DAB+ multiplex of internet radio streams, with ETI and EDI as outputs, encoded by ODR-AudioEnc or by a command of your own. Each station chooses its channel mode (stereo, mono or parametric stereo in DAB+; stereo, joint stereo, dual mono or mono in DAB) or is fed by an external encoder. Parametric stereo is only used when chosen. It is software on a computer: nothing is transmitted and no receiver has been tried. See `docs/STATIONS.md`.

## Channel coding and OFDM model

The OFDM of the air interface is to be generated in the FPGA. `include/synwave/channel_coding.hpp` and `include/synwave/ofdm.hpp` are a reference model of it on a host, to compare that design with (ETSI EN 300 401, transmission mode I): energy dispersal (clause 10), the punctured convolutional code with equal error protection of set A (clause 11), time interleaving (clause 12), the common interleaved frame with its padding (clause 13) and the transmission frame (clause 14): null symbol, phase reference symbol, three symbols of FIC and 72 of MSC, QPSK, frequency interleaving, differential modulation and guard interval. `Modulator::push` takes logical frames of the multiplexer and gives 196 608 complex samples (96 ms at 2.048 MS/s) for every four, with a mean power of one in each symbol.

Limits: no transmitter identification (TII), no time stamps for single-frequency networks, no multiplex reconfiguration (a change of the sub-channels starts the interleaving again), no filtering or crest factor reduction. It is slow and it keeps one bit in a byte. The tests demodulate and decode its own output without noise, and check published values of the standard (the dispersal sequence, puncturing vectors, the size of every protection profile and the frequency interleaver); no receiver or other equipment has read it.

## Multiplex configuration

`include/synwave/multiplex_config.hpp` reads the ensemble, its sub-channels and services from a sectioned text (`docs/examples/multiplex.conf`) and refuses what the FIC cannot carry, naming the line.

## Two paths, statistics and faults

`include/synwave/link_stats.hpp` follows the AF sequence numbers (lost, repeated, late, restarted source). `include/synwave/redundancy.hpp` receives a stream over one or two paths and delivers each packet once and in order; how it is used and what it does not do is in `docs/RUNNING.md`. `include/synwave/fault.hpp` is a simulated path that loses, repeats, delays and damages datagrams from a seed, for the host tests (`tests/test_edi_redundancy.cpp`). All of it runs on a computer.

## Service

`synwave-muxd` (`include/synwave/service.hpp`) runs the multiplexer continuously: inputs by file, TCP, UDP or ZeroMQ (`include/synwave/zmq.hpp`), outputs to files and the network, to several destinations if wanted, time stamps and service information. It is described in `docs/RUNNING.md`.

## Forwarding

`synwave-ediforward` (`include/synwave/edi_forward.hpp`) takes an EDI stream from UDP or TCP and sends the same AF packets on over UDP, with or without PFT, and over TCP. Every output is off until the settings turn it on (see `docs/RUNNING.md`).

## FM engine inputs

The engine can also take its audio from a bank of inputs (`input_bank.hpp`): a primary and a backup RTP stream, each with its own resampler, loop and detectors, an emergency file and a notice in memory. The change of source on a fault is made in the engine. With `--scenario` the two streams come from **simulated** input modules (`sim_input_module.hpp`).

## Today

A check of the planned frequency against the FM and DAB target bands, the FM composite model and the basic RDS generator, the EDI input reader, the DAB FIC generator, a multiplexer with ETI and EDI output, the PFT layer, the configuration text of the multiplex and a reference model of the channel coding and OFDM, in C++, with host tests. A service connects the multiplexer to sources by file or network, with time stamps and optional service information. The multiplexer signals packet components, service linking and frequency information, and makes the packets from data groups of another program. EDI has been exchanged with programs of Opendigitalradio on one computer; no equipment has been tried. EDI can also go over two network paths, joined at the input, with loss statistics and fault injection for the tests; tried on the host and over the loopback address only. A single frequency network and the loss of the time reference are simulated too, on a host only; nothing is emitted. DAB services can also use unequal error protection or set B of equal error protection. A forwarder (`synwave-ediforward`) sends a received EDI stream on over UDP and TCP, and an FM signal engine writes blocks of composite for a simulated FPGA. Every network output is off by default. The chain service can also code real audio (from a file, a web stream, a sound card, AES67 or RTP) with the encoders of SYNWAVE-ENCODER, and has an installer for Debian; no source is on unless written. Nothing is transmitted.

![Architecture](../images/architecture.svg)
