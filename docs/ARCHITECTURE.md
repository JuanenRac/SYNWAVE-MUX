# SYNWAVE-MUX architecture

Multiplexing per broadcast standard, for FM and DAB.

It takes frames from SYNWAVE-ENCODER. SYNWAVE-MUX makes the FM composite and the RDS data; the OFDM of DAB is to be generated in the FPGA, not on the compute module.

Flow: SYNWAVE-ENCODER (frames) -> SYNWAVE-MUX (DAB and FM plans) -> Modulation (FPGA stage).

## Scope of the first laboratory step

FM only, one carrier, no power amplifier. SYNWAVE-MUX builds the FM composite (MPX) and the RDS data; SYNWAVE-ENCODER only prepares audio and service signalling. Everything runs on a host with synthetic signals; nothing has run on SYNWAVE hardware.

## Composite model

`MpxEncoder` makes one composite sample per left/right sample pair: the mono sum, the 38 kHz difference signal, the 19 kHz pilot (about 9 %) and RDS on 57 kHz (three times the pilot, so locked to it). A composite sample of 1.0 stands for the reference deviation (75 kHz at most). `rds.hpp` holds the RDS block coding, the group scheduler and a decoder used by the tests. All settings come from a configuration text, see `docs/examples/mux.conf`.

## EDI input

`include/synwave/edi.hpp` is the model of a DAB+ multiplex arriving as EDI from an external encoder or multiplexer, so that SYNWAVE can transmit and monitor a multiplex whose audio was coded elsewhere. The reader is strict: a frame that is not exactly what the settings allow is rejected with a named reason (`Error`), and nothing is repaired.

- AF layer: the `AF` sync, payload length, sequence number, version byte (CRC flag, major, minor) and payload type `T` (TAG packet), followed by a CRC-16 (polynomial 0x1021, initial value 0xFFFF, inverted result) over everything before it. The length must match the bytes received exactly; a missing CRC is rejected while `require_crc` is on.
- TAG items: a four-character name, a length in bits (a whole number of bytes) and the value. The first item must be the protocol item `*ptr` (`DETI`), at most one `deti` item is allowed, sub-channel items `est<n>` (n from 1 to `max_sub_channels`) must not repeat, `*dmy` padding is allowed and any other name is rejected unless `allow_unknown_tags` is on. Limits on the payload size and the number of items keep a frame from growing without bound.
- `StreamReader` also checks that sequence numbers follow each other modulo 65536 (`strict_sequence`); one gap costs one rejection.
- `include/synwave/edi_synth.hpp` generates synthetic frames (valid ones from a few parameters, and the building blocks to break them in a chosen way) and a seeded random generator for the fuzz-style tests.
- All limits come from a configuration text, see `docs/examples/edi.conf`.

The layout of the DETI and sub-channel items is the project's model and has to be checked against the published standard before it is used with a real stream. Nothing here has seen a real EDI source or run on SYNWAVE hardware. No audio codec is involved: the audio arrives already coded.

## Today

A check of the planned frequency against the FM and DAB target bands, the FM composite model and the basic RDS generator and the EDI input reader, in C++, with host tests. There is no DAB multiplexer and no connection to the other stages yet.

![Architecture](../images/architecture.svg)
