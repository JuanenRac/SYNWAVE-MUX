# Running the DAB multiplex service

`synwave-muxd` makes one logical frame every 24 ms from the multiplex configuration and the data of each sub-channel. It is a simulation on a computer: nothing is transmitted and no device is driven. Every use of the network is off until the settings turn it on.

## Build and start

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
build/synwave-muxd --config docs/examples/muxd.conf --check
build/synwave-muxd --config docs/examples/muxd.conf
```

`--check` reads the settings and the multiplex configuration without opening sockets or writing outputs. The settings are explained in `docs/examples/muxd.conf`, the multiplex in `docs/examples/multiplex.conf`. Relative paths start at the folder of the settings file.

## Inputs

For each sub-channel, `input.N` is `silence` (zeros), `file:PATH` (the raw sub-channel bytes, looped; for DAB+ a file of whole super frames), `zmq:ADDRESS:PORT` (see below), `tcp:ADDRESS:PORT` (the service listens, the encoder connects and sends AF packets) or `udp:ADDRESS:PORT` (AF packets or PFT fragments). From a network source the service takes the sub-channel item whose identifier is N, or else the first one; from an audio encoder (EDI with the STI-D profile, `DSTI`) it takes the first stream. Either way the item must hold exactly one logical frame of the sub-channel (bit rate times 3 bytes). A source is buffered for `prebuffer_frames` before it is used; without data the sub-channel sends zeros and the state shows `stale` or `buffering`.

### EDI encoders

An encoder of others feeds a `tcp` or `udp` input with the EDI of the STI-D profile, as ODR-AudioEnc does with `-e tcp://ADDRESS:PORT` or `-e udp://ADDRESS:PORT`, with `--fec=N` for PFT with Reed-Solomon over UDP and `-T` for time stamps. From its own items the state takes `level_left` and `level_right` (`ODRa`) and `encoder`, the name and version of the program (`ODRv`). A time stamp shows as `timestamp_ahead_ms`: how far ahead of the clock of this computer the frame says it is to be on air. It is shown only; the multiplexer stamps its own frames. A UDP input also shows `pft_recovered_fragments` (fragments that never arrived in packets that were rebuilt anyway) and `pft_lost_packets` (packets given up).

With `reorder_window = N` (0 to 64 packets, 0 and off by default) a network input of one UDP path holds up to N packets while one is missing or late, and hands them on in order; each packet held adds 24 ms. The same key exists for `synwave-ediforward`. ODR-AudioEnc 3.6.0 with `--fec` over UDP can complete its packets out of order: set `reorder_window = 4` for it, or the audio has a fault now and then.

### ZeroMQ encoders

With `zmq_enabled = on` (off by default), `input.N = zmq:ADDRESS:PORT` listens for one encoder that publishes over ZeroMQ, as ODR-AudioEnc does with `-o tcp://ADDRESS:PORT` (DAB+, or DAB with `--dab`), at the bit rate of the sub-channel. The service speaks the wire protocol itself (ZMTP 3.0, NULL mechanism), without the ZeroMQ library. Each message has a header with version 1, the size and two audio levels, which the state file shows as `level_left` and `level_right` (0 to 32767), and then whole logical frames; a message of another size counts as `rejected`. There is no authentication or encryption (CurveZMQ is not supported): listen on the loopback address or on a network you trust. While the switch is off such an input opens nothing, sends zeros and shows `disabled`. The DAB chain service asks for `mux.zmq_enabled = on` with a `zmq:` source.

`tests/e2e_encoders.py` runs the real ODR-AudioEnc of Debian over ZeroMQ (DAB+ and DAB) and over EDI (TCP, and UDP with FEC and time stamps); the workflow `Interop` runs it in Debian trixie. `tests/test_captures.cpp` replays, on every build, what that encoder and ODR-DabMux sent in such a run (`tests/data/captures`, recorded by `tests/capture_inputs.py`; the sound is made by the script). Other encoders have not been tried.

## IPv6 and multicast inputs

Every address an input reads from (`input.N`, `input2.N` and `packet.N.ADDRESS` of `synwave-muxd`; `input` and `input2` of `synwave-ediforward` and of `synwave-signal-dab`) may be IPv4 or IPv6, numeric. An IPv6 address is written in brackets: `udp:[::1]:12000`, `tcp:[2001:db8::1]:9100`. An IPv6 input takes IPv6 only.

A UDP input on a multicast address joins the group: `udp:239.1.2.3:12000`, `udp:[ff15::1]:12000`. The system chooses the interface unless it is written: `udp:239.1.2.3@192.168.1.5:12000` (the address of the interface) and `udp:[ff15::1%eth0]:12000` (its name or number; only a number on Windows). Nothing is joined unless such an address is written. Without more, anyone who can send to the group reaches the input. `~` and an address after it take the datagrams of that one sender only (source-specific multicast): `udp:232.1.2.3~10.0.0.9:12000`, `udp:232.1.2.3@192.168.1.5~10.0.0.9:12000`, `udp:[ff35::1%eth0~fd00::2]:12000`. It is a filter of the network stack, not authentication, and the switches and routers on the way have to allow it: use a network you trust. It has been tried on the loopback address over IPv4 only. Outputs and listening addresses other than these inputs (`udp_address`, `tcp:` destinations, `edi_tcp_listen`, `control_listen`) stay IPv4.

The tests read IPv6 and IPv4 multicast over the loopback interface; no IPv6 multicast has been exchanged, and no network switch or router has been in the way.

## More destinations

`destination.1` to `destination.16` send the same AF packets (same sequence numbers) to more places, each on its own. A destination is off until `destination.N.enabled = on`, so it can be kept in the file and switched off:

| Line | What it does |
|---|---|
| `udp:ADDRESS:PORT` | one AF packet in each datagram; a multicast address can be used (it then stays in the local network) |
| `udp:ADDRESS:PORT pft` | PFT fragments |
| `udp:ADDRESS:PORT pft fec=2` | PFT with Reed-Solomon, so that 2 fragments of a packet may be lost (0 to 5; 0 corrects damaged bytes only) |
| `tcp:ADDRESS:PORT` | connects to a server and sends AF packets; after a cut it connects again within a second |
| `tcp:ADDRESS:PORT hold=2000` | the same, and what is made during a cut of up to that many milliseconds (24 to 60000) is sent when the connection is back |

A `pft` destination may also carry:

| Option | What it does |
|---|---|
| `spread=96` | the fragments of a packet leave over that many milliseconds (a multiple of 24, up to 144) beside those of the packets after it, so that a burst of losses takes a few fragments of several packets, which the Reed-Solomon makes up for, and not most of one. It adds that much delay, and fragments of several packets arrive mixed: a receiver of this project needs `reorder_window` |
| `mtu=1200` | largest datagram, 64 to 16000 bytes (1400 when not written) |
| `source=1`, `dest=2` | the PFT header carries these addresses (0 to 65535) |

`synwave-ediforward` takes the same `destination.N` lines, beside its other outputs.

The state file lists them under `destinations`: `enabled`, `packets` and, for UDP, `errors` (datagrams the system did not take), `fec` and `spread_ms` or, for TCP, `connected`, `connections`, `held` (packets waiting for the connection) and `discarded` (packets made while there was no connection; what is lost is not sent again). A TCP destination without a connection counts as an alarm. Over UDP nothing tells whether anything arrives.

## Changes while running

With `watch_multiplex = on` (off by default) the service reads `multiplex_file` about once a second. A changed file is taken at once, without stopping, when the ensemble identifier, the sub-channels and the services and their components are the same: labels, programme type, language, announcements, service linking, frequencies and the other service information may change. The state file has `multiplex_updates` and, after a refusal or an error in the file, `multiplex_refused` with the reason. Replace the file in one step (write another and rename it). Run `--check` first to see whether a configuration is usable.

A change of the organisation (sub-channels, services, components) is refused unless `reconfiguration = on` (off by default). Then it is a multiplex reconfiguration (EN 300 401 clause 6.5): FIG 0/0 carries the change flags and the CIF from which it applies, the whole configuration to come is sent marked as the next one, and `reconfiguration_lead_cifs` frames later (248, about 6 s, unless written) the multiplex changes without stopping. The CIF count goes on; a sub-channel that keeps its identifier keeps its source and, at the same bit rate, what it had waiting. A new sub-channel with an `input.N` line has its socket opened when the change is announced. A source whose bit rate changes may send the new size from the announcement on. The state has `reconfiguring` and `reconfigurations`. A sub-channel that shrinks or leaves does so 15 frames before the announced one (clause 6.5), because the time interleaver of the transmitter spreads each frame over 16 CIFs: ETI and EDI carry its new size from then on (a source that changes its bit rate has its new frames taken from then), while its capacity units stay reserved until the announced frame, when growing and new sub-channels start. The I/Q signal of this project sends what is left in the interleaver in those units; a test reads it back and finds every bit, without noise. The identifier and the transmission mode of the ensemble only change with a restart. No receiver has followed one of these changes.

## Transmission modes

`mode = 1` to `4` in `[ensemble]` (1 when not written). Mode III has 128 bytes of FIC in each frame. Modes II to IV were removed from the later editions of EN 300 401 and are here for equipment that still asks for them. The I/Q model (`iq_file`) makes all four, and the DAB signal engine takes the one written in its `transmission_mode`. In the workflow `Interop` the I/Q of the four modes is compared symbol by symbol with what ODR-DabMod makes from the ETI of the same run (correlation of 0.99 or more).

## Packet mode data

`input.N = packets` makes the packets of a packet mode sub-channel (EN 300 401 clause 5.3.2) from MSC data groups made by another program. Each `packet.N.ADDRESS` line (address 1 to 1021, as in the multiplex) is `dir:FOLDER` (each file one data group, sent in the order of the names, again and again) or `udp:ADDRESS:PORT` (one data group in each datagram, at most 256 waiting). The addresses take turns, and padding packets fill the rest. With `fec_scheme = 1` on the sub-channel the Reed-Solomon FEC of clause 5.3.5 is added. Each address can be stopped and let go on by remote command (`packet`), and the state lists under `packet_addresses` its data groups `waiting` and `sent` and whether it is `on`. The tests read the packets back and check the CRCs and the code words; no receiver has decoded them.

## Remote control

With `control_listen = ADDRESS:PORT` (off by default) one program at a time can send commands, one a line, and gets one line of JSON for each. With `control_token` nothing is done before `auth TOKEN`, and a token is required to listen anywhere but the loopback address. There is no encryption.

| Command | What it does |
|---|---|
| `help`, `status`, `show` | the commands, the state, the multiplex in use |
| `label ensemble "Text" ["Short"]`, `label 4001 "Text"` | changes a label now |
| `pty 4001 4`, `pty 4001 off` | dynamic programme type (not with `control_file`) |
| `announce 1 traffic 1`, `announce 1 off` | announcement on a cluster (not with `control_file`) |
| `input 1 off`, `input 1 on` | silences a sub-channel, or lets its source through again |
| `destination 2 off`, `destination 2 on` | switches a `destination.N` |
| `reload` | reads the multiplex file now; a new organisation as `reconfiguration` allows |
| `reconfigure` | reads it now and announces the new organisation |
| `settings` | the switches and figures in use |
| `set KEY on`, `set KEY off` | `time_stamps`, `mnsc_time`, `watch_multiplex`, `reconfiguration` |
| `set KEY NUMBER` | `tist_offset_ms` (0 to 600000), `tai_utc` (32 to 255; refused while it comes from `tai_utc_file`), `reconfiguration_lead_cifs` (24 to 248) |
| `packet 9 1 off`, `packet 9 1 on` | stops, or lets go on, the data groups of a packet address of a sub-channel |

Labels changed by command last until the file changes or the service starts again; what `set`, `input`, `destination` and `packet` change lasts until the service starts again, and nothing is written to the settings file.

## Two network paths

The same stream can travel twice. On the way out, `udp2_address` and `udp2_port` send every datagram to a second address too. On the way in, `input2.N = udp:ADDRESS:PORT` adds a second path to a `udp` input: both must carry the same datagrams from one source (same AF sequence numbers). A packet that either path brings, or that the fragments of both rebuild together, is used once and in order. A missing packet is waited for until `redundancy_window` later ones (default 8, one packet is 24 ms) are held. With two paths only packets with a right AF CRC are taken.

The state of each network input then shows `seq_lost`, `seq_duplicated`, `seq_reordered`, `seq_restarts` and, under `paths`, the datagrams, the damaged ones, the packets and the losses of each path. A packet lost at the very end of a stream cannot be counted.

## EDI and protection: what is and is not implemented

The framing follows the public specifications ETSI TS 102 821 (DCP: AF and PFT layers) and ETSI TS 102 693 (EDI). What has been exchanged with other software is in the table; no equipment has been tried.

| Item | State |
|---|---|
| AF packets: header, sequence number, CRC, TAG packet | implemented, output and input |
| Fragments of several packets sent mixed (`spread=`), reordering on input (`reorder_window`) | implemented, between programs of this project |
| TAG items `*ptr`, `deti` (FIC, time stamp), `est<n>` | implemented; modes I to IV |
| TAG items `info`, `nasc`, `frpd`, `*dmy` | accepted and ignored on input, not sent |
| PFT fragments with header CRC and optional source and destination addresses | implemented |
| Reed-Solomon RS(255,207) protection and interleaving | implemented; settings for up to 5 lost fragments of a packet |
| Two-path merging | a method of this project, not part of those specifications |
| Several destinations (`destination.N`), each with its own PFT and FEC; multicast destinations | implemented |
| Exchange with the programs of Opendigitalradio | ODR-DabMux to `synwave-muxd` and `synwave-muxd` to ODR-DabMod over UDP with PFT, Reed-Solomon and lost fragments, on one computer (`tests/interop_odr.py`); ODR-AudioEnc over EDI (TCP, UDP with PFT and FEC, time stamps) and ZeroMQ (`tests/e2e_encoders.py`), and recordings of both programs replayed (`tests/test_captures.cpp`) |
| IPv6 and multicast groups on input | implemented (see "IPv6 and multicast inputs") |
| TCF files of the TAG items (without AF), IPv6 output, source-specific multicast, retransmission requests | not implemented |
| Security or authentication of the stream | not implemented; use it on a network you trust |

## Forwarding an EDI stream

`synwave-ediforward` takes one EDI stream and sends it on, without the multiplexer. Every output is off until the settings turn it on.

```sh
build/synwave-ediforward --config docs/examples/ediforward.conf --check
build/synwave-ediforward --config my-forward.conf
```

| Setting | What it does |
|---|---|
| `input = udp:ADDRESS:PORT` | takes AF packets or PFT fragments arriving there; `input2` adds a second path |
| `input = tcp:ADDRESS:PORT` | connects to a program that serves AF packets, such as `edi_tcp_listen`, and connects again after a cut |
| `input = tcp-listen:ADDRESS:PORT` | waits for one source to connect |
| `udp_*`, `udp2_*`, `pft_*` | sends over UDP, with the same settings as the output of `synwave-muxd`; the PFT protection is made anew |
| `tcp_listen = ADDRESS:PORT` | serves the AF packets to at most 8 programs |
| `tcp_connect = ADDRESS:PORT` | pushes the AF packets to a server, and connects again after a cut |

The AF packets go out byte for byte, so sequence numbers, FIC, time stamps and data stay those of the source. A packet with a wrong length or CRC is not forwarded (`rejected` in the status file). Settings that would send the stream back to its own input are refused; a loop through another computer or forwarder is not detected. What is sent over TCP while nothing is connected is lost, and a program that falls more than 1 MiB behind is disconnected. TCP carries AF packets only, not PFT fragments. There is no authentication; use it on a network you trust. It has been tried on the loopback address only.

## Signalling

Labels and extended labels, date and time, country, language, programme type, announcements, packet mode components, service linking, frequency information, services of other ensembles and announced changes are set in `multiplex.conf`; announcements and dynamic programme types are switched with `control_file`. All of it is in [SIGNALLING.md](SIGNALLING.md).

## Live ETI

`eti_tcp_listen = ADDRESS:PORT` (off by default) sends every ETI(NI) frame, with its time stamp, to each program connected there (at most 8): 6144 bytes every 24 ms, the first byte of a connection being the first byte of a frame. A program that falls more than 1 MiB behind is disconnected; the state shows `eti_tcp_clients` and `eti_tcp_clients_dropped`. There is no authentication, so listen on the loopback address or on a network you trust. This is a TCP stream of this service, not a G.703 or V.11 line of ETS 300 799.

## Time stamps

With `time_stamps = on` each frame carries the time (TIST in ETI, the time stamp of the DETI item in EDI). `tai_utc` is the difference between TAI and UTC in seconds, set by hand, so nothing needs the Internet. `tai_utc_file` takes it instead from a leap second bulletin on disk (the `leap-seconds.list` form that the time zone package of a system carries), read again about once an hour; the service does not download it, and does not start when the file says nothing about now. The state has `tai_utc` and `tai_bulletin` (`none`, `current` or `expired`; an expired one is still used).

With `mnsc_time = on` (off by default) the date and time also travel in the MNSC field of ETI and EDI, one group every four frames, for programs that read the clock there. In the workflow `Interop` it is read back beside that of ODR-DabMux. On Linux the service warns when the system clock is not synchronised, and `require_synced_clock = on` refuses to start then. A jump of the clock of more than a second moves the multiplex instead of sending a burst (`resyncs` in the state).

With `require_synced_clock = on` the clock is also asked about once a second while running. If it loses its source, time stamps go on for `time_holdover_s` seconds (default 0) and are then left out until it is synchronised again; `time_reference` in the state says `synchronised`, `holdover` or `lost`. With `require_synced_clock = off` it says `not_required`.

## Single frequency network (simulation)

`include/synwave/sfn.hpp` models the receiving end on a host: a site takes stamped frames, waits, and says at which instant each one would be emitted. Nothing is emitted, `synwave-muxd` does not use it and no radio equipment has been tried with it. The stamp of the multiplex is the time of the frame plus `tist_offset_ms`, which has to cover the slowest network path and the processing of the site; the site then adds its own static delay.

| Item | Where it comes from |
|---|---|
| Time stamp in ETI(NI) (TIST) | ETSI ETS 300 799 |
| Time stamp in EDI (UTCO, seconds, TSTA in units of 1/16.384 MHz) | ETSI TS 102 693 |
| Logical frame of 24 ms, guard interval of mode I (504 samples at 2.048 MHz) | ETSI EN 300 401 |
| `within_guard_interval`: delays and path lengths of two sites against the guard interval | geometry; no terrain or signal levels |
| Late, too early, missing and duplicate frames, and the limits of the waiting room | method of this project, simulated |
| Clock of a site: drift, holdover, limit of the time error, time to lock again | method of this project, simulated; the figures are settings, none is a default |
| Muting: a site starts muted, a missing frame mutes its slot, an untrusted clock disarms it and only a new order arms it | method of this project, simulated |

The host tests (`tests/test_sfn.cpp`) feed two sites over paths with different delays and jitter from a fixed seed. They say nothing about the accuracy of a real clock, network or transmitter.

## Checking the output with other programs

Set `eti_file`, `edi_file` or `iq_file` (or, to read while it runs, `edi_tcp_listen` or `eti_tcp_listen`), let the service run and stop it. These programs are not part of SYNWAVE and are not included; the lines below follow their usual options, so compare them with the version you have. None of these checks has been done yet.

```sh
etisnoop -i out.eti                              # FIC contents, CRCs and repetition of the FIGs
dablin -f eti out.eti                            # play a service from the ETI file
dablin -f edi out.edi                            # the same from the EDI file
nc 127.0.0.1 9100 | dablin -f edi                # live, with edi_tcp_listen
nc 127.0.0.1 9101 | dablin -f eti                # live ETI, with eti_tcp_listen
welle-cli -f out.iq -c 5A -p "Radio One"         # I/Q at 2.048 MS/s; choose the sample format welle-cli expects
```

`iq_format` is `cf32` (default), `cs16` or `cu8`, interleaved I and Q. I/Q takes 16 MB for each second in `cf32` and every output file is limited by `file_max_mb` (it is then renamed to `*.1`), so keep captures short and write them to a fast disk. The first 15 logical frames of the I/Q signal are incomplete (time interleaving). `welle-cli` and other receivers have not been tried; with transmission modes II to IV use a program that still knows them.

The super frames that SYNWAVE-ENCODER makes by itself carry silent audio, so a player shows the labels, the dynamic label and the slideshow, not sound.

## Stop, supervision and state

SIGINT or SIGTERM stops the service after the frame in hand; output files stay complete. The status file is one line of JSON, replaced in one step, so another program can read it at any moment. Example systemd units are next to the example settings in `docs/examples`.

## The whole DAB chain as one service (simulation)

`tools/synwave_chain.py` runs `synwave-muxd` and, for each sub-channel that needs one, a `synwave-encoderd` of SYNWAVE-ENCODER, which sends it EDI over the loopback address. It needs Python 3.9 or later, the two programs built and two files: `docs/examples/chain.conf` (sources, outputs, supervision) and the multiplex configuration.

```sh
python3 tools/synwave_chain.py --config docs/examples/chain.conf --check
python3 tools/synwave_chain.py --config docs/examples/chain.conf
```

The programs have to be in the `PATH`, be named with `encoder_program` and `mux_program`, or be where the installer puts them: beside `synwave_chain.py` (`/opt/synwave/dab`) or in `/opt/synwave/encoder`. Each sub-channel takes `silence` (DAB+ super frames of silent audio with the dynamic label), `aac:INPUT` or `mp2:INPUT` (real audio, below), `external:FILE` (DAB+ from an encoder of your own, run by `synwave-encoderd`), `tcp:ADDRESS:PORT` or `udp:ADDRESS:PORT` (EDI from an encoder of your own that runs by itself), `zmq:ADDRESS:PORT` (the same over ZeroMQ), `file:PATH` (bytes already coded, DAB+ or Layer II), `packets` (packet mode data, with one `packet.N.ADDRESS = dir:FOLDER` or `udp:ADDRESS:PORT` line for each packet address, as in `synwave-muxd`) or `none`. `channel_mode.N` (`auto`, `mono`, `stereo`, `joint_stereo`, `dual_mono`, `parametric_stereo`) is handed to the `synwave-encoderd` of a `silence`, `aac:`, `mp2:` or `external:FILE` sub-channel; without it nothing is said, and two channels are coded apart. The encoder refuses what cannot be coded (`docs/SUPPORT_MATRIX.md` of SYNWAVE-ENCODER) and the chain does not start: DAB+ has no dual mono, parametric stereo needs `aac:`, and an external program takes only mono or stereo, which sets what it is fed. ETI and EDI go to the files and local network ports written with `mux.` keys.

### Several multiplexes, and the cores they use

Up to four multiplexes run at once, **one chain service for each**, with settings, folders and ports of its own. The first one is
`synwave-chain` as above; the others are `synwave-chain@2` to `@4` (`tools/install_chain.sh --multiplexes 4` writes their settings, and each
is off until it is enabled: `systemctl enable --now synwave-chain@2`).

| Multiplex | Settings | Statistics | Encoder ports | EDI, ETI |
|---|---|---|---|---|
| 1 | `chain.conf` | `/run/synwave-chain/statistics.json` | 9500 + sub-channel | 9410, 9411 |
| 2 | `chain-2.conf` | `/run/synwave-chain-2/statistics.json` | 9600 + sub-channel | 9412, 9413 |
| 3 | `chain-3.conf` | `/run/synwave-chain-3/statistics.json` | 9700 + sub-channel | 9414, 9415 |
| 4 | `chain-4.conf` | `/run/synwave-chain-4/statistics.json` | 9800 + sub-channel | 9416, 9417 |

The multiplexer and each encoder are processes of their own. `cpu_affinity` says on which cores they run: `auto` (when not written) keeps them on
the fast cores of a machine with two kinds, such as the four Cortex-A76 of an RK3588, and restricts nothing where all are alike, such as a CM5; `off`
and a list such as `4-7` are the other values, and `cpu_affinity.mux` or `cpu_affinity.N` set one program apart. Linux only; no board with two kinds
of core has been tried.

`tests/load_full.py` runs four multiplexes and eight FM signal engines at once (simulation) and prints the CPU and memory they took. Its figures are
those of the computer that runs it.

### Real audio: the `aac:` and `mp2:` sources

`aac:` makes DAB+ (a `dab+` component), `mp2:` classic DAB (a `dab` component); both are coded by the encoders of SYNWAVE-ENCODER. None is on unless written: the example and the installer start with silence. HE-AAC, which DAB+ always uses at 48 kbit/s and below, may need a patent licence; obtaining any licence that applies is the responsibility of whoever uses it. It is enabled as shipped.

| Source | What it takes |
|---|---|
| `aac:file:PATH` | An audio file in a loop. PCM WAV at 48 kHz, mono or stereo, 16 or 24 bit, is read by the encoder; any other file is decoded by ffmpeg |
| `aac:http://...` | An Icecast or Shoutcast stream: the encoder fetches it, ffmpeg decodes it and its titles become the dynamic label. A server that redirects to https needs the `https://` address |
| `aac:https://...`, `aac:http://....m3u8` | ffmpeg fetches and decodes it (no titles). The certificate of `https://` is checked against the authorities of the system |
| `aac:alsa:DEVICE` | A sound card or USB input (`arecord -L` lists them; `plughw:` converts to 48 kHz stereo) |
| `aac:sdp:FILE`, `aac:rtp:ADDRESS:PORT` | An AES67 stream, or RTP with 16-bit stereo PCM at 48 kHz |
| `aac:test:SIGNAL` | A test signal of the encoder: `tone`, `tone:HZ` (20 to 20000), `sweep`, `noise` or `channels` |

A server whose certificate is self-signed, expired or of another name gives no audio (`no_audio`). Add its authority to the system, or write `tls_verify.N = off` for that source alone, which accepts any server that answers. An HLS playlist over https is admitted with a warning (in the log and in the interfaces): the address that is written is checked, the further addresses that the playlist names (other playlists, segments) are not, a limit of ffmpeg.

The same inputs work with `mp2:`. An address with a user name or password is not taken. `pad_file.N` and `slides_dir.N` add the label and the slideshow; `sbr.N = on` uses HE-AAC above 48 kbit/s; `silence_after_s.N` sets when a quiet input is told. `psy_model.N` (`improved`, `classic`, `tuned`) chooses the psychoacoustic model of the encoder (without it, its own choice). `resample.N = on` (off without it) lets the encoder itself convert a `file:` at another rate; a raw file (16 bit stereo, not WAV) also needs `input_rate.N` (8000 to 192000).

`input_backup.N` names a second input, written as after `aac:` (`file:audio/emergency.wav`, `test:tone` and so on), that takes over while the first gives nothing or only silence for `backup_after_s.N` seconds (10); the first is taken back after `backup_return_s.N` seconds of sound (5; 0 at once). `stereo_alarm_after_s.N` (0, off, when not written) names in the meters a side that is silent or two sides in opposite phase for that long (`stereo_fault`). The statistics then tell `audio.backup` with `active` and `switches`. None of this is on unless written, it needs a SYNWAVE-ENCODER that has these settings, and the raw format of a decoded backup is the one of the first input. Tried against a stand-in for the programs only.

The VU meters are written apart every `levels_interval_ms` (100 as shipped, at least 50; 0 switches it off) beside the statistics file, and the statistics are written again as often while there is an `aac:` or `mp2:` source (`levels_interval_ms` in the statistics says how often; without such a source, or with 0, `statistics_interval_ms` alone counts).

An input that stops is tried again by the programs themselves, and silence is coded in its place meanwhile, so the multiplex never stops. In the statistics each of these sources has `"source": "external"` (coded outside the multiplexer), `"codec"` (`aac` or `mp2`), `"input"` (`file`, `http`, `https`, `alsa`, `sdp`, `rtp` or `test`; the address itself is not written) and `"audio"`: `state` (`waiting`, `starting`, `ok`, `silent`, `no_audio`), `restarts`, `starved_frames` and `level`, the VU meters (`peak_dbfs`, `rms_dbfs`, `hold_dbfs` and `clip` as left and right, `silent`, `silent_s`). With `no_audio` the state of the service is `degraded` and a line in the log says which input to check.

On Debian or Raspberry Pi OS "trixie" (x86-64 or arm64, such as a Compute Module 5), `sudo sh tools/install_chain.sh` installs ffmpeg and alsa-utils, builds both programs (the encoder from the SYNWAVE-ENCODER repository, or from `--encoder FOLDER`), writes `/etc/synwave/chain.conf` with silent sources and installs `synwave-chain.service` without enabling it. Edit the sources, check them with `python3 /opt/synwave/dab/synwave_chain.py --config /etc/synwave/chain.conf --check` and start it with `systemctl enable --now synwave-chain`. It has not been run on a CM5.

### An external DAB+ encoder

Another DAB+ encoder than the one of SYNWAVE can be used too. It is a separate program that you install and run yourself, and it can be connected in two ways:

- **EDI**, the way of ODR-AudioEnc and other encoders that feed a multiplexer. Write `source.1 = tcp:127.0.0.1:9201` and point the EDI output of the encoder at that address, at the bit rate of the sub-channel. The service does not start or stop that program. The statistics show the source as `external`, and the state of the input is under `mux`.
- **Standard output**: `source.1 = external:external.conf`, where the program writes DAB+ super frames and `synwave-encoderd` runs it (see `docs/CODEC_STAGES.md` of SYNWAVE-ENCODER).

The licence and the patents of that program are yours to check. ODR-AudioEnc, for example, mixes licences (Apache 2.0, LGPL, GPL and, for its HE-AAC part, the licence of the Fraunhofer FDK AAC library, which grants no patent licence); HE-AAC is covered by patents. SYNWAVE does not include, link or distribute it. Over ZeroMQ write `source.1 = zmq:127.0.0.1:9201` instead. The chain service is tested with a stand-in that codes no audio (`tests/external_encoder_stand_in.py`); `synwave-muxd` itself is tested with ODR-AudioEnc over EDI and ZeroMQ (`tests/e2e_encoders.py`, workflow `Interop`).

A program that ends, or whose frame count stands still, is started again, waiting longer each time in a row. The statistics file is JSON replaced in one step: `state` (`starting`, `running`, `degraded`, `stopped`), for each program its `pid`, `restarts`, `stalls` and `last_exit`, and the state of the multiplexer and of each encoder (`null` when a program has not written one). It also carries the ensemble identifier and labels and the source and bit rate of each sub-channel, as configured when the service started. `origin` is `SIMULATED`: nothing is on air. SYNWAVE-SERVER on the same computer reads the file when `SYNWAVE_DAB_CHAIN_FILE` names it (off by default).

For systemd, see `docs/examples/synwave-chain.service` (installed by `tools/install_chain.sh`); it replaces `synwave-muxd.service`. It has not been installed on a CM5.

The unit runs with `DynamicUser`, whose state directory other users cannot enter. For another program to read the statistics, set `statistics_file = /run/synwave-chain/statistics.json` in the settings of the service; the unit creates that folder.

### Applying a new multiplex configuration

Off unless the settings of the chain name `apply_file`. SYNWAVE-SERVER on the same computer writes that file when an engineer applies a multiplex from SYNWAVE-STUDIO; this service only reads it, so make its folder writable by the user of the server and by nobody else: whoever writes there changes the multiplex. It is one JSON object, replaced in one step:

```json
{"service": "synwave-apply", "request_id": "1", "action": "apply", "created": "2030-01-01T00:00:00Z", "multiplex": "[ensemble]..."}
```

An `apply` may also carry `network`, the network settings of the chain as one object; with it `multiplex` may be left out
(the one in use stays). Without it the network settings in use stay.

```json
{"network": {"zmq_enabled": true, "watch_multiplex": true,
             "inputs": [{"subchannel": 1, "address": "127.0.0.1", "port": 9201}],
             "destinations": [{"id": 1, "kind": "udp", "address": "192.0.2.10", "port": 12000, "pft": true, "fec": 2, "enabled": true}]}}
```

It takes the place of `mux.zmq_enabled`, `mux.watch_multiplex`, `mux.destination.*` and the `zmq:` sources of the settings
file as a whole (what it leaves out is off), is checked and tried like a multiplex, and `revert` brings back both. The
statistics file has `network` with what is in use and `apply.takes_network: true`.

An `apply` may also carry `sources`, the audio sources chosen there, with or without `multiplex` and `network`:

```json
{"sources": [{"subchannel": 1, "codec": "aac", "input": "https://radio.example/stream", "channel_mode": "stereo",
              "sbr": false, "silence_after_s": 30, "tls_verify": true}]}
```

`subchannel`, `codec` (`aac` or `mp2`) and `input` are needed. A source may also carry `psy_model`, `resample` (true or false, `file:` inputs), `input_rate` (a raw file with `resample` true), `input_backup` with `backup_after_s` and `backup_return_s`, and `stereo_alarm_after_s`; `input` may be a `test:` signal. Packet data is chosen with `codec` `packets` and no `input`:

```json
{"subchannel": 7, "codec": "packets", "packets": [{"address": 5, "input": "dir:epg"}, {"address": 6, "input": "udp:127.0.0.1:9130"}]}
```

`dir:FOLDER` is a folder inside `audio_dir`, `udp:IP:PORT` takes one data group a datagram. `apply.source_fields` of the statistics lists what is taken beyond the basic fields (`psy_model`, `resample`, `input_rate`, `test_input`, `input_backup`, `stereo_alarm_after_s`, `packets`), for a client that has to know. The list is complete: each sub-channel in it takes this source instead of what the settings file says for it, the others follow the file, and an empty list returns all of them to the file. Without `sources` the chosen ones stay. What is taken from there is stricter than the file: `file:NAME` and `sdp:NAME` are names inside `audio_dir` (the installer sets `/srv/synwave/audio`; without it files are refused, and so is a link that leads out of it), addresses without user name or password and without spaces or quotes, `alsa:` `default`, `hw:`, `plughw:`, `sysdefault` or `dsnoop` devices, `rtp:ADDRESS:PORT`; an unknown field refuses the whole list. A sub-channel with a ZeroMQ input in the network settings takes no source. The statistics file has `apply.takes_sources: true` and `audio_settings`, the `aac:`, `mp2:` and packet sources in use with their input as written (`chosen: true` for those of the list): this is the one place of the file with addresses of inputs, and SYNWAVE-SERVER shows them only to who may configure.

| Step | What happens |
|---|---|
| New request | Taken once, and only when `created` is less than a minute from the clock of the service. |
| Check | `synwave-muxd` and the encoders check the new text with `--check`, and every `source.N` must still have its sub-channel. A refusal changes nothing and restarts nothing. |
| Trial | The programs are started again with it, which stops the outputs for a moment. It is kept when the multiplexer and the encoders count frames within `apply_trial_ms` with none of them ending. |
| Failure | Otherwise the one before is started again. |
| `"action": "revert"` | The same, with the configuration that ran before the last one kept. |

The statistics file then has an `apply` object: `request_id`, `action`, `state` (`idle`, `applying`, `applied`, `rejected`, `rolled_back`), `detail`, `revision` (SHA-256 of the multiplex in use) and `can_revert`. The file in `multiplex_file` is never written: what is applied is kept in `data_dir/applied` and used after a restart, until that file is changed by hand. The new configuration is a restart of software on a computer, not a reconfiguration of a transmitting ensemble (no change is announced in FIG 0/0 ahead of time). Tried over the loopback address only; nothing has run on a CM5.

## FM signal engine (simulation)

`synwave-signal-fm` turns a WAV file into blocks of 5 ms of FM composite. The blocks go through the shared memory area to a **simulated** FPGA on a virtual clock, and what that model would emit is written to a file. Nothing is transmitted, no device is driven and nothing here arms or sets RF.

```sh
build/synwave-signal-fm --config docs/examples/signal_fm.conf --check
build/synwave-signal-fm --config docs/examples/signal_fm.conf --input programme.wav --output blocks.swfb
```

The input is RIFF/WAVE, one or two channels, PCM of 16, 24 or 32 bits or float of 32 bits, 8 to 192 kHz, at most 256 MiB. `--seconds N` sets the length; with `loop = true` the file starts again until then. The last line of output starts with `simulated=1` and counts blocks, late and empty events, restarts, samples that reached the ceiling, the largest deviation and the trim of the resampler.

| Stage | What it does |
|---|---|
| Asynchronous resampler (`async_resampler.hpp`) | Source rate to 48 kHz, trimmed by up to 100 ppm from the level of the input buffer (`drift_loop.hpp`) |
| Audio | Gain, pre-emphasis (50, 75 or off) and a ceiling; with `audio_processor = true` the multiband processor instead (below) |
| Second filter | 15 kHz low-pass and change to 192 kHz |
| Composite | `MpxEncoder`: mono sum, difference on 38 kHz, pilot, RDS when turned on |
| Multiplex power | Measured as ITU-R BS.412 (60 s, 0 dBr = a 19 kHz sine) and printed; with `mpx_power_control = true` (off by default) the audio is turned down to stay at or below 0 dBr, never the pilot or RDS |
| Blocks | 960 samples of 32 bits; 2^31 stands for 150 kHz of deviation |

### Multiband audio processor

`audio_processor = true` (off by default) puts the FM audio processor of SYNWAVE-ENCODER between the input gain and the composite, in place of the pre-emphasis, the ceiling and the change to 192 kHz above: phase rotator, level control, five bands with compressor and limiter (and, when asked for, a level control of their own), limiter of the pre-emphasis boost, clipper with 15 kHz filter and final limiter. `processor_file` and `preset_file` name its station settings and its sound (`docs/examples/fm_processor.conf` and `fm_processor.preset`, whose keys are those of SYNWAVE-ENCODER); without them the defaults and the neutral sound are used, and `--check` reads them. Its pre-emphasis is always `preemphasis_us` of the settings file. It adds its own latency (4.5 ms with the defaults), and the fade of a stop is applied to what comes out of it.

The last line of a run then also gives `processor=1`, `latency_ms`, `input_peak`, `output_peak`, `agc_gain_db`, `band_agc_gain_db` and `band_reduction_db` (five values), `hf_reduction_db`, `clip_percent` and `bad_samples`; peaks, reductions and clipped share are the largest of the run, the gains the last read. `ceiling_hits` stays 0, since the processor does its own limiting.

The processor is a copy of the headers of SYNWAVE-ENCODER. It has been checked with synthetic signals on a computer only: its load on the compute module has not been measured and nobody has judged its sound.

### Inputs, choice of the source and emergency file

```sh
build/synwave-signal-fm --config docs/examples/signal_fm.conf --scenario docs/examples/signal_fm_scenario.conf
```

With `--scenario` the audio does not come from a WAV file: two **simulated** input modules send a primary and a backup RTP stream (997 Hz and 1499 Hz tones) with the state of their signal, and the scenario says for how long, which faults happen and which orders the operator gives. The output prints one `simulated=1 event` line for each change of source. `--output` also writes the block file. See `docs/examples/signal_fm_scenario.conf`.

- **RTP input** (`rtp.hpp`): L16 or L24, one or two channels, packets put back in order, two paths joined (the first copy wins), a new source identifier believed after five packets in a row. A missing packet is waited for `reorder_ms` (10) and then replaced by the previous one fading away; after 20 ms of gap it is silence. The state of an input module travels in a header extension (identifier 1, four bytes; bit 0 signal present, bit 1 locked): without either the source is not usable even if packets arrive. `rtp_port.hpp` receives such a stream over UDP; it is **off by default**, listens on the loopback address unless told otherwise and can be limited to one sender. No program opens it yet; it has been tried over the loopback address only.
- **Detectors** (`detectors.hpp`), per input, on the samples as they arrive: silence (both channels below -50 dBFS for 10 s; cleared by 1 s above -47 dBFS), frozen audio (the same 100 ms again and again, or a constant value, for 5 s; a tone with a whole number of periods in 100 ms counts as frozen) and opposite phase (correlation below -0.8 for 30 s; only a warning). Exact digital silence is silence, not frozen audio.
- **Choice of the source** (`input_bank.hpp`): primary, backup, emergency file, notice. The backup takes over when the primary has no usable content for 2 s or is silent or frozen; the file when neither input is good for 10 s. An input must be good for 30 s before going back, and automatic changes are at least 10 s apart unless what plays stops being usable. Changes are cross fades of 50 ms (500 ms on the way back). An operator order is immediate and kept until `auto`; if the ordered stream fails, the emergency file plays.
- **Emergency file and notice**: WAV, at most 64 MiB, held in memory and played in a loop with a cross fade of 50 ms. A file that is missing or broken is a warning. With nothing at all to play the carrier keeps pilot and RDS without audio and, after `silent_off_s` (600), the chain of blocks ends and the engine is held until it is started again.

The order of the sources and the operator orders are given by calls and by the scenario; there is no control socket yet and SYNWAVE-BROADCAST is not connected. No AES3, analogue or MPX module exists: the input module is a simulation.

The multiband processor is off unless `audio_processor` turns it on. The power meter and its gain control are a copy of those of SYNWAVE-MEDIA; they have been checked on synthetic signals only, not against a measuring receiver.

**Shared area** (`fm_area.hpp`): a header of 128 bytes and 4 slots of 4096 bytes, each with a queue item of 32 bytes. The engine writes the data and then moves the producer counter; the reader moves the consumer counter and reports the time, the state and the counts of late and empty events. On Linux the area is a memfd. Handing its descriptor to another process is not implemented: engine and simulated FPGA run in one program.

**Block file** (little-endian): 32 bytes of header (`SWFB`, version 1, flags with bit 0 = simulated, sample rate, samples per block, deviation of full scale in hertz, zeros), then each block as its queue item followed by the samples. It holds about 0.8 MB for each second; `max_output_mb` limits it.

## DAB signal engine (simulation)

`synwave-signal-dab` takes one ensemble as EDI from the network and hands one logical frame every 24 ms through a shared memory area to a **simulated** FPGA. Nothing is transmitted and no device is driven.

```sh
build/synwave-signal-dab --config docs/examples/signal_dab.conf --check
build/synwave-signal-dab --config docs/examples/signal_dab.conf
```

The input is UDP (AF packets or PFT fragments, with an optional second path) or a TCP server such as `edi_tcp_listen` of `synwave-muxd`. `transmission_mode` (1 to 4; 1 when not written) is the mode of the ensemble the equipment takes; frames of another mode are refused. The first good frame says which ensemble this is; another one, and damaged packets, are refused. These rules are a method of this project:

| Case | What the engine does |
|---|---|
| Order | Frames are placed by their count; `buffer_frames` (20) are held before the first one leaves, which starts a group of four |
| Missing frame | A substitute: the same sub-channels, the FIC last seen for that place in the group of four, every data byte 0x55, marked as substitute |
| Counter | The engine writes its own CIF count (FIG 0/0 and the CRC of its FIB); it does not jump when the source changes |
| Drift of the source | With the average level (about 1.5 s) 10 frames above or below the wanted one, five are left out or repeated; a burst of losses is not taken for drift |
| Input lost | After `file_after_ms` the emergency ETI file, if one of the same ensemble is set; back after `return_after_ms` of good input. Without a file the frames end after `off_after_ms` |

**Multiplex reconfiguration:** with `reconfiguration = on` (off by default) the engine follows a change of the organisation that the source announces in FIG 0/0 (EN 300 401 clause 6.5). Another organisation is taken only while such a change is announced, or up to 2 s after the last announcement; otherwise it is refused like another ensemble, and so it always is with the switch off. A sub-channel that shrinks or leaves changes 15 CIFs before the rest, and for those 15 frames the table of the logical frame still gives it its old capacity units, with length 0 when it has left, so that the time interleaver of the modulator can be emptied. The generation number of the logical frame goes up at each change. While a change is under way no frame is left out or repeated for drift, and the announced CIF count is moved with the engine's own count. An emergency file of the old organisation is no longer played. If every announcement is lost on the way, the new organisation is refused: restart the engine. Tried with `synwave-muxd`'s own multiplexer only; no other multiplexer, FPGA or receiver has taken part.

**Single frequency network:** with `sfn_enabled = on` each frame is held until its time stamp plus `sfn_delay_ms` and leaves `sfn_lead_ms` before that instant; nothing is rewritten, a missing instant gets a substitute, and without `time_reference = simulated` nothing is delivered. There is no real 1 PPS or time reference: the clock of the computer stands for it.

The delivered frames can be sent on as EDI (`udp_*`, `pft_*`, off by default) and written to a file (`output_file`: 32 bytes of header `SWDB`, then each queue item with its logical frame). The logical frame is a header of 32 bytes, a table of 8 bytes for each sub-channel, 96 bytes of FIC (128 in mode III), the data and a CRC-32C; modes II to IV are named in the flags of the header (`include/synwave/dab_area.hpp`). The area has 4 slots of 8192 bytes.

`tests/test_signal_dab.cpp` runs the engine on a virtual clock with losses; `tests/e2e_signal_dab.py` runs `synwave-muxd`, a relay that drops datagrams and the engine over the loopback address, once alone and once as two sites of a network with different losses. Not done: ETI over the network as input, selection among several sources, FIG 0/10 rewriting, a control socket, and any check with a receiver.
