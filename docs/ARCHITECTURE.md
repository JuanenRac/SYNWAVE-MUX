# SYNWAVE-MUX architecture

Multiplexing per broadcast standard, for FM and DAB.

It takes frames from SYNWAVE-ENCODER. How the FM multiplex and data services are split with the FPGA is not decided yet.

Flow: SYNWAVE-ENCODER (frames) -> SYNWAVE-MUX (DAB and FM plans) -> Modulation (FPGA stage).

## Scope of the first laboratory step

FM only, one carrier, no power amplifier. SYNWAVE-MUX builds the FM composite (MPX) and the RDS data; SYNWAVE-ENCODER only prepares audio and service signalling. Everything runs on a host with synthetic signals; nothing has run on SYNWAVE hardware.

## Composite model

`MpxEncoder` makes one composite sample per left/right sample pair: the mono sum, the 38 kHz difference signal, the 19 kHz pilot (about 9 %) and RDS on 57 kHz (three times the pilot, so locked to it). A composite sample of 1.0 stands for the reference deviation (75 kHz at most). `rds.hpp` holds the RDS block coding, the group scheduler and a decoder used by the tests. All settings come from a configuration text, see `docs/examples/mux.conf`.

## Today

A check of the planned frequency against the FM and DAB target bands, the FM composite model and the basic RDS generator, in C++, with host tests. There is no DAB multiplexer and no connection to the other stages yet.

![Architecture](../images/architecture.svg)
