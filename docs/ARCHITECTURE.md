# SYNWAVE-MUX architecture

Multiplexing per broadcast standard, for FM and DAB.

It takes frames from SYNWAVE-ENCODER. How the FM multiplex and data services are split with the FPGA is not decided yet.

Flow: SYNWAVE-ENCODER (frames) -> SYNWAVE-MUX (DAB and FM plans) -> Modulation (FPGA stage).

## Today

A check of the planned frequency against the FM and DAB target bands, in C++, with tests. There is no multiplexer.

![Architecture](../images/architecture.svg)
