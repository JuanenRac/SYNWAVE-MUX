# Changelog

All notable changes to this project are documented here.

## [Unreleased]

- Project manifest: maturity `functional`, shown by the README files and the banner. Tried with automated tests and simulation, not on real hardware.

## [0.1.2] - Signed station package, DAB modes, new inputs and encoder options

### Added

- UDP multicast inputs can name the one sender to take (source-specific multicast): `udp:232.1.2.3~10.0.0.9:12000`, `udp:[ff35::1~fd00::2]:12000`. Without `~` nothing changes. Tried on the loopback address over IPv4; `docs/SIGNALLING.md` also no longer says that a reconfiguration is never announced.
- DAB chain service: the sources of an apply request, and the settings file, may name test signals (`test:`), a backup input (`input_backup`, with `backup_after_s` and `backup_return_s`), a stereo alarm (`stereo_alarm_after_s`) and, from an apply request, packet data addresses; `source_fields` says so, and the statistics tell the backup in use. All off unless written.
- The package build gives one installable package for arm64 and one for amd64 (`tools/make_package.py`), each with its installer; `install_stations.sh --programs FOLDER` sets up the stations from it with no compiler and no download from a repository.
- UDP, TCP and ZeroMQ inputs of `synwave-muxd`, `synwave-ediforward` and `synwave-signal-dab` take IPv6 addresses (`[::1]:12000`), and UDP inputs join IPv4 and IPv6 multicast groups, on the interface written after the address if any.
- `synwave-signal-dab`: transmission modes II, III and IV (`transmission_mode`, 1 when not written); the logical frame for the FPGA names the mode in its flags and carries 128 bytes of FIC in mode III.
- `synwave-signal-dab`: with `reconfiguration = on` (off by default) it follows a multiplex reconfiguration announced by the source, keeping the capacity units of a sub-channel that shrinks or leaves for the 15 CIFs its time interleaving needs.
- `synwave-signal-fm`: the multiband FM audio processor of SYNWAVE-ENCODER can take the place of the pre-emphasis and ceiling stages (`audio_processor`, off by default), with its station settings and sound in `processor_file` and `preset_file` and its meters in the last line of a run.

### Changed

- CI: CodeQL Action 4.39.7.

### Fixed

- `synwave-signal-dab`: when it writes its own CIF count, the announced CIF of a reconfiguration ("occurrence change" of FIG 0/0) moves with it.

### Tests

- The host model of the DAB modulator is compared sample by sample with the reference DAB modulator of SYNWAVE, that of SYNWAVE-RF, in the four transmission modes, with the three kinds of protection, a reconfiguration and a lost frame (`tests/test_reference_modulator.cpp`, built with `-DSYNWAVE_DABMOD_REFERENCE=<checkout>`).

## [0.1.1] - Third party encoders, delivery options, DAB modes and remote orders

### Added

- `synwave-muxd` and `synwave-ediforward`: a PFT destination can spread the fragments of each packet over up to 144 ms (`spread=`), so that a burst of losses is made up for, and set its datagram size and PFT addresses (`mtu=`, `source=`, `dest=`). Off unless written.
- `synwave-muxd` and `synwave-ediforward`: `reorder_window` holds packets of a single UDP path for a missing or late one. Off by default.
- `synwave-ediforward`: `destination.N` lines, each with its own protection, and a TCP destination that keeps what is made during a cut.
- State of the EDI inputs: audio levels and name of the encoder, how far ahead its time stamp is, fragments recovered and packets lost.
- `synwave-muxd`: the date and time in MNSC (`mnsc_time`, off by default) and the TAI-UTC difference from a leap second bulletin on disk (`tai_utc_file`).
- Remote control: `settings`, `set KEY VALUE` and `packet SUBCHANNEL ADDRESS on|off`; `show` lists the components of each service and the destinations.
- I/Q model (`iq_file`) for transmission modes II, III and IV; the four modes are compared with ODR-DabMod.
- Recordings of what ODR-AudioEnc and ODR-DabMux send, replayed in the tests of every build.

### Fixed

- Reconfiguration: a sub-channel that shrinks or leaves now does so 15 frames before the announced one (EN 300 401 clause 6.5), and its data still in the time interleaver is sent in the capacity units it had.
- PFT: fragments that arrive after their packet was rebuilt are no longer counted as recovered.
- The interoperability tests no longer depend on downloading the TAI-UTC bulletin.

## [0.1.0] - DAB transmission modes, live reconfiguration, remote control and packet mode

### Added

- DAB chain service: `source.N = packets` with `packet.N.ADDRESS` lines carries packet mode data (data groups of a folder or a UDP port).
- `synwave-muxd`: with `reconfiguration = on` (off by default) a change of the sub-channels or services is announced in FIG 0/0, with the configuration to come sent ahead as the next one, and made without stopping.
- `synwave-muxd`: remote control over TCP (`control_listen`, off by default; `control_token`): state, multiplex, labels, programme type, announcements, silencing a sub-channel, switching a destination, reload and reconfigure.
- `synwave-muxd`: packet mode data (`input.N = packets`) from data groups of a folder or a UDP port, with padding and the Reed-Solomon FEC of `fec_scheme = 1`.
- Transmission modes I to IV (`mode` in `[ensemble]`): FIC, ETI and EDI.
- `synwave-muxd`: a TCP destination can keep what is made during a cut (`hold=` in `destination.N`) and send it after.
- `tests/interop_odr.py` and the workflow `Interop`: EDI with PFT and FEC from ODR-DabMux to the multiplexer and from the multiplexer to ODR-DabMod with PFT fragments lost on the way, modes I, II and IV in ODR-DabMod, and the encoder ODR-AudioEnc over ZeroMQ and EDI.
- Package build (started by hand): the mux part of the compute module as a package that, once signed and published with a release, Studio can install and take back.

### Fixed

- EDI input: a TAG packet padded with zeros to a multiple of 8 bytes, as ODR-DabMux sends it, was refused as truncated (the multiplexer, the forwarder and the DAB signal engine).

### Performance

- Less processor time in the multiplexer: table driven CRC and Reed-Solomon, sub-channel queues without copies byte by byte, and fewer wake-ups while waiting for a frame.

## [0.0.9] - Own loudness leveller and the full list of station languages

### Added

- Streaming stations: our own loudness leveller, towards -23 LUFS with a true peak limit of -2 dBTP. It runs inside the service (the library `libsynwave-leveller.so`, built by the installer), looks 400 ms ahead, does not amplify silence and takes a small part of the processor time of the loudnorm filter of ffmpeg.
- Streaming stations: the leveller is chosen for the service (`leveller` in the settings file or `PUT /leveller`) and for each station (field `leveller`): `synwave` or `loudnorm`. `GET /status` answers `leveller`, `levellers`, `loudness_target` and `leveller_in_use` of each station.
- Streaming stations: when our leveller is not installed, loudnorm takes over and the station has the alarm `LEVELLER_FALLBACK`; `leveller_fallback = off` leaves the loudness as it is instead.
- Streaming stations: `GET /status` lists in `languages` every language code of ETSI TS 101 756 a service can announce, each with its English name and its language tag.

### Changed

- Streaming stations: **our leveller is the one as shipped** (it was loudnorm). An installation that does not write `leveller` changes with the update; `leveller = loudnorm` keeps loudnorm.
- Streaming stations: **writing ETI and EDI to files is off as shipped** (it was on). The live outputs over TCP and UDP are unchanged. An installation that needs the files and has not chosen them with `PUT /files` turns them on with that request or with `write_eti_file = on` and `write_edi_file = on`.
- DAB chain: the example settings no longer write ETI and EDI files unless their lines are uncommented.
- Streaming stations: the audio that goes to the encoder is copied once less.

## [0.0.8] - Encoder choice of each station with our own by default and lower processor use

### Added

- The status of the stations service lists in `encoder_capabilities` what each encoder takes: codings, channel modes, bit rates and its own options.
- A station may set `psy_model` (`improved`, `classic` or `tuned`) for synwave-encoder.
- DAB+ in mono above 144 kbit/s is refused when the station is coded by ODR-AudioEnc, which ends with an error there.
- Streaming stations: `encoder = synwave`, the encoder of SYNWAVE-ENCODER; a station may ask for `synwave` or `odr` (field `encoder`), `PUT /encoder` changes the general one, and with `encoder_fallback` ODR-AudioEnc takes over when ours is missing or keeps failing (alarm `ENCODER_FALLBACK`, `encoder_in_use` in the status).
- Streaming stations installer: builds `synwave-encoderd`; `--encoder FOLDER` and `--no-odr`.
- Chain service: `psy_model`, `resample` and `input_rate` of a source, in the settings and in an apply request, listed in `source_fields`.
- Chain service: `levels_interval_ms` (100): the VU meters, and the statistics with them, every 100 ms while there is real audio.
- Streaming stations: writing ETI and EDI to files can be switched off, each one on its own, with `write_eti_file` and `write_edi_file` in the settings file or `PUT /files`; `GET /status` answers `files`, and `outputs` leaves the file that is off empty. Both stay on as shipped. With them off nothing is written to the disk all the time (useful on an SD card).

### Changed

- Streaming stations: **the encoder as shipped is now synwave-encoderd** (it was ODR-AudioEnc). An installation that does not write `encoder` changes with the update; `encoder = odr` keeps ODR-AudioEnc.
- Streaming stations: the level meter and the watch for dead air take much less CPU, with the same figures.

## [0.0.7] - Up to 32 stations in one multiplex, checked https certificates and an installer fix

### Fixed

- Streaming stations installer: `chain_cpu.py` is copied too. Without it the chain stopped at start and the multiplex wrote no ETI or EDI.

### Changed

- A multiplex of 24 to 32 services can be configured: when the configuration and the labels do not fit in the FIC together, the configuration goes out every 192 ms instead of every 96 ms. Before, 24 services with slideshow and more than 25 without were refused. Smaller multiplexes are unchanged.
- Streaming stations: up to 32 stations of one multiplex (16 before).
- `tests/load_full.py` measures the design load of 24 services at 48 kbit/s for each of four multiplexes and eight FM signal engines.
- Streaming stations: the certificate of `https` addresses has to be good, with a switch for each station (`tls_verify`, on as shipped), the alarm `CERTIFICATE` and `tls` in the status. Before, an address whose certificate failed was still read by ffmpeg without the check. HLS over https is admitted with a warning: only the written address is checked (also said by the chain service in its log).

## [0.0.6] - Four DAB multiplexes at once, real audio sources and network inputs and outputs

- README (eight languages) and architecture page: what the repository does today and the current number of automated tests.
- Up to four DAB multiplexes at once: a chain service for each (`synwave-chain@2` to `@4`, `install_chain.sh --multiplexes`), and `cpu_affinity` to keep the multiplexer and the encoders on the fast cores of a machine with two kinds (`auto` by default, `off` or a list). The first chain is as it was. `tests/load_full.py` runs four multiplexes and eight FM signal engines at once (simulation) and reports CPU and memory.
- CI: a push starts the workflow only on `main`, so a pull request is checked once.

### Changed

- Chain service: the TLS certificate of `https://` sources is now checked; `tls_verify.N = off` accepts any certificate for one source. The further addresses named inside an HLS playlist are not checked by ffmpeg.
- Documentation: DAB+ HE-AAC (enabled) may require a patent licence, which is the responsibility of the user.

### Added

- Chain service: a request of `apply_file` may carry `sources`, the `aac:` and `mp2:` sources chosen from another program, checked strictly, tried and reverted like a multiplex; files only from `audio_dir`. The statistics have `apply.takes_sources` and `audio_settings`.
- Chain service: sources `aac:INPUT` (DAB+) and `mp2:INPUT` (DAB) code real audio with the encoders of SYNWAVE-ENCODER from an audio file, an HTTP or HTTPS stream, a sound card, AES67 or RTP, with every channel mode that each codec has, `sbr.N` and `silence_after_s.N`. None is on unless written.
- Chain service: the statistics say for each of these sources its codec, input, audio state (`ok`, `silent`, `no_audio`), restarts and VU meter levels; `degraded` while a source gives no audio (statistics schema 1.3, additions only).
- `tools/install_chain.sh`: one step installation of the chain on Debian trixie, x86-64 and arm64, with the encoder where the service finds it; the service is left off.
- End to end test of the real audio sources on arm64 (`tests/e2e_audio.py`): tones through every channel mode, decoded from ETI and EDI with the receiver dablin, streams cut and reconnected.
- Streaming stations: `channel_mode` of each station (DAB+: stereo, mono, parametric stereo; DAB: stereo, joint stereo, dual mono, mono) and `channel_modes` in the status with what the configured encoder takes; `{channels}`, `{channel_mode}` and `{ps}` for a command of your own.
- Streaming stations: `external_encoder` takes a station from an encoder of your own over ZeroMQ, or EDI over TCP or UDP; off by default.
- Streaming stations: `PUT /network` for ZeroMQ, further EDI destinations and live changes of names, all off by default, and `network` and `outputs` (ETI and EDI files, listening ports, UDP destinations) in the status.
- Chain service: `channel_mode.N` hands the channel mode of a sub-channel to its `synwave-encoderd`, which refuses what cannot be coded.
- Chain service: a request of `apply_file` may carry the network settings, checked, tried and reverted like a multiplex.
- `synwave-muxd`: `input.N = zmq:ADDRESS:PORT` takes a sub-channel from an encoder that publishes over ZeroMQ, as ODR-AudioEnc does (DAB+ and DAB), without the ZeroMQ library, when `zmq_enabled = on` (off by default); the audio levels it reports are in the state file. No authentication or encryption. The DAB chain service takes `source.N = zmq:ADDRESS:PORT` with `mux.zmq_enabled = on`.
- `synwave-muxd`: `destination.1` to `destination.16` send the EDI to more places, each with its own PFT and Reed-Solomon protection over UDP, or to a TCP server that is connected to again after a cut, each switched with `destination.N.enabled` (off by default), with figures for each one in the state file.
- `synwave-muxd`: with `watch_multiplex = on` (off by default) a changed multiplex file is taken without stopping when only labels and service information change; a change of the organisation is refused with the reason.
- Test with the real ODR-AudioEnc over ZeroMQ and EDI and with two EDI destinations (`tests/e2e_encoders.py`, run by hand). Simulated audio, no radio.
- Streaming stations: the addresses of the streams are not trusted. Redirections, playlist entries, HLS segments and logos are followed only with http or https and to the internet; the new setting `private_networks` names the networks of your own that are allowed, and a refused station raises the alarm `BLOCKED`. ffmpeg goes through a proxy of the service that applies the same rule (`docs/STATIONS.md`).
- Titles of Ogg streams (Vorbis and Opus comments) and of old `ICY 200 OK` servers as dynamic label.
- Long run of ten stations with failing sources on arm64 (workflow `Soak`, `tests/soak_stations.py`): every station comes back, the multiplex goes out without a hole, and CPU time and memory are reported. Simulated sources, no radio; not tried on a CM5.

### Changed

- Streaming stations: parametric stereo is no longer left to the encoder at 48 kbit/s or less; it is only used when chosen, and DAB+ at those rates is coded with SBR.
- Streaming stations: the wait before a failed source is tried again doubles (`retry_s` 2 up to `retry_max_s` 120 seconds; `probe_s` up to `probe_max_s`) instead of staying fixed; a playlist gives its next entry at each new try.
- Streaming stations: the clock of a live stream is followed by leaving out or repeating single samples.
- Streaming stations: `sbr` of a station is given to the encoder only above 48 kbit/s; at 48 or less the encoder chooses and keeps parametric stereo.

### Fixed

- Titles in Windows 1252 or UTF-8 encoded twice, with HTML character references or with `';` inside; characters the label of DAB cannot hold are made plain or left out, and a label never starts with `#`.
- Logos with a transparent background are laid on white; a very large picture is refused; a logo address that redirects is followed, and one that failed is tried again.
- An encoder that stops taking audio is started again, and an error of one station no longer stops the audio of the others.

## [0.0.5] - Create and edit DAB multiplexes with level meters

### Multiplex editor of the streaming stations (`docs/STATIONS.md`)

- The ensemble (label, short label, EId, ECC) is changed through the API and no longer only in the settings file.
- A station can be DAB+ (HE-AAC and AAC LC) or DAB (MPEG-1 Layer II, ODR-AudioEnc `--dab`), with equal error protection 1-A to 4-A for DAB+ and unequal error protection 1 to 4 for DAB, as the standard requires; capacity units follow the protection and each station reports its own. Every multiple of 8 from 32 to 192 kbit/s is taken for DAB+.
- The order of the services of the multiplex can be changed.
- Whole multiplexes are saved, loaded, duplicated and deleted by name, with their logos, or emptied to start a new one; the status says which saved one is in use and whether it has changed.
- The output (multiplexer and encoders) is stopped and started; while stopped the streams are still decoded and measured.
- A stream can be measured and listened to before it is added (`POST /preview`, `GET /listen/0`).
- Level meters: peak, RMS, held peak, full scale and dead air of each channel, on `GET /levels` for fast refresh. A station without audio now has no levels (`null`) instead of -90 dBFS.
- What is refused carries a code and its numbers, so that a client can say it in its own language.

### Signalling of the DAB multiplex (`docs/SIGNALLING.md`, example `docs/examples/multiplex_signalling.conf`)

- Packet mode signalling: packet components in programme and data services with 32-bit identifiers (FIG 0/2, 0/3, 0/8, 0/13, 0/14). The packets themselves are not made here.
- Service following: service linking (FIG 0/6), frequency information for DAB, FM, DRM and AMSS (FIG 0/21) and services of other ensembles (FIG 0/24); announced changes of a component (FIG 0/20).
- Extended labels (FIG 2) in UTF-8 or UTF-16 with the text control field, or the older form with a short label. Labels now take every character of the EBU Latin set, such as letters with accents; secondary components have labels and language; a service may have a country code of its own.
- A programme type that follows what is on, switched with the control file.
- Every label and piece of service information goes out at least once a second and the service following databases at least every 10 s, the most overdue first; a configuration that cannot is refused.
- Announcements: in every 96 ms for 5 s and then once a second; the control file now takes one type for each announcement and cluster 255 for alarms; a service has at most 7 clusters and no alarm flag of its own; the configuration information is sent with `alarm = on`; FIG 0/8 is sent for every secondary component.
- Date and time is left out while the time reference is lost.

- Test of the stations: the number of a stand-in stream is read as a number before it goes into a response header.

- Streaming stations: the alarms name the source that plays at that moment; just after a change of source the report could lack the backup or fallback warning.
### Added

- Streaming stations: `sbr` of a station (HE-AAC, false as shipped). With `true` ODR-AudioEnc gets `--sbr`, which up to 48 kbit/s also turns parametric stereo off; a command of your own takes it as `{sbr}` (1 or 0). `GET /status` says `sbr_available` only when the configured encoder can take it. With `false` nothing changes: the encoder still chooses from the bit rate, so SBR is already used up to 80 kbit/s (`docs/STATIONS.md`). Not tried with a receiver.
- Streaming stations into a DAB+ multiplex (`tools/synwave_stations.py`, guide in `docs/STATIONS.md`): each station has a stream, a backup address and a fallback file, loudness levelling, level meters, its title as dynamic label and its logo as slide, is encoded with ODR-AudioEnc and ODR-PadEnc (installed by the user, not part of this repository) and multiplexed to ETI and EDI. A loopback API adds, changes and removes stations and gives the levels and the audio of each one, also on the audio output of the computer. No radio output.
- One step installer for Debian and Raspberry Pi OS trixie on x86-64 and arm64 (`tools/install_stations.sh`), and ten example stations for laboratory tests (`docs/examples/stations.example.json`). The workflow `Stations` runs ten synthetic streams end to end with the real encoder on both architectures; not tried on a CM5 or with a receiver.
- DAB chain service: with `apply_file` (off by default) it takes a new multiplex configuration from another program of the computer, checks it, starts the programs again with it and brings back the one before when they do not run or on request. A refused configuration restarts nothing and the multiplex file of the operator is never written. Simulation only; not tried on a CM5.
- EDI input: frames with the STI-D profile (`DSTI`, ETSI TS 102 693), which an audio encoder sends to a multiplexer, are read by the network inputs of `synwave-muxd`; `allow_sti` (off by default) does the same for the reader.
- DAB chain service: `source.N = tcp:ADDRESS:PORT` or `udp:ADDRESS:PORT` takes the sub-channel from an external encoder over EDI. The end-to-end test runs both ways of an external encoder (EDI and super frames on standard output) with a stand-in that codes no audio; no real encoder has been tried, and no audio codec is included.

### Changed

- Project manifest: `evidence` is now `simulator`, from `tests/e2e_chain.py` (the chain into a simulated FPGA, workflow `Chain`). The maturity does not change; nothing has run on hardware.
- README (eight languages) and architecture page: service linking, frequency information and packet components are signalled; the number of automated tests.

## [0.0.4] - FM and DAB signal engines and the DAB chain service

### Added

- DAB signal engine: outside a single frequency network it runs on a steady clock, so a correction of the time of the computer does not disturb it. The end-to-end test waits for the engines to listen and judges only a run without timing events.
- DAB signal engine: the drift of the source is judged on the average level of the buffer, so that a burst of losses or late datagrams no longer makes it repeat or leave out frames.
- DAB signal engine `synwave-signal-dab` (`include/synwave/dab_engine.hpp`, example in `docs/examples/signal_dab.conf`, guide in `docs/RUNNING.md`): it takes an ensemble as EDI (UDP with PFT and two paths, or TCP), orders the frames, stands in for lost ones with marked substitutes, keeps its own CIF count, corrects the drift of the source, falls back to an emergency ETI file and hands logical frames with a CRC-32C (`dab_area.hpp`) to a simulated FPGA through the shared area. On the same input it can hold each frame for its time stamp in a single frequency network and send what it delivers as EDI again. Network output and the network mode are off by default. Tested with packet loss on a virtual clock and end to end over the loopback address. Simulation only; nothing is transmitted.
- FM signal engine: the audio gain of the MPX power control is multiplied in double precision.
- FM signal engine: the multiplex power after ITU-R BS.412 is measured and printed, and with `mpx_power_control = true` (off by default) the gain of the audio, never of the pilot or RDS, keeps it at or below 0 dBr (`mpx_power.hpp`, a copy of the one of SYNWAVE-MEDIA). Synthetic signals only.
- DAB chain service statistics: the ensemble identifier and labels and the bit rate of each sub-channel; the systemd example creates a folder under `/run` where another program can read the file.
- DAB chain service `tools/synwave_chain.py` (example `docs/examples/chain.conf`, unit `docs/examples/synwave-chain.service`, guide in `docs/RUNNING.md`): it runs `synwave-muxd` and one `synwave-encoderd` of SYNWAVE-ENCODER for each sub-channel that needs one, from one settings file and the multiplex configuration, starts again a program that ends or stops counting frames and writes their state to one statistics file, marked as simulated. No audio is coded, so a tone is not a source; network outputs stay off unless written. SYNWAVE-SERVER does not read the statistics yet. Tried end to end over the loopback address only, not on a CM5.
- README (eight languages) and architecture page: the EDI forwarder, the unequal protection and set B and the FM signal engine under what is here today.
- Inputs of the FM signal engine: RTP streams with L16 or L24 audio (`rtp.hpp`), a primary and a backup, each following the clock of its sender; detectors of silence, frozen audio and opposite phase (`detectors.hpp`); the choice of the source with cross fades and operator orders, an emergency file and a notice held in memory, and the end of the block chain when there is nothing left to play (`input_bank.hpp`). `synwave-signal-fm --scenario` runs it with two simulated input modules; see `docs/RUNNING.md` and `docs/examples/signal_fm_scenario.conf`. The UDP port of an RTP input is off by default. Simulation and loopback only; nothing is transmitted.
- RTP input: the size of one audio frame is computed in the width of the packet length it is compared with.
- Shared FM area: the offset of the samples inside a slot is a named byte count.
- FM signal engine `synwave-signal-fm` (`include/synwave/signal_fm.hpp`, guide in `docs/RUNNING.md`, example in `docs/examples/signal_fm.conf`): a WAV file in, a file of 5 ms blocks of FM composite out, with pre-emphasis, a 15 kHz limit, pilot and RDS. Simulation only; nothing is transmitted.
- Shared memory area between the engine and its reader (`fm_area.hpp`, a memfd on Linux) and a simulated FPGA that takes the blocks at their time on a virtual clock (`sim_fpga_fm.hpp`).
- Asynchronous resampler with a ratio trimmed in parts per million and the loop that follows the clock of the source (`async_resampler.hpp`, `drift_loop.hpp`), checked on synthetic signals on a host.
- Protection profiles of the whole audio range: unequal error protection (`protection = uep`, short form of FIG 0/1, tables 8 and 15 of EN 300 401) and equal error protection of set B (`protection = eep-b`), in the FIC, the ETI and EDI type and protection level, the multiplex text and the channel coding model. Host tests only.
- EDI forwarder `synwave-ediforward` (`include/synwave/edi_forward.hpp`, example in `docs/examples/ediforward.conf`): takes one stream from UDP (AF or PFT, one or two paths) or TCP (connecting or listening) and sends the AF packets on byte for byte over UDP, with or without PFT and its FEC, and over TCP (serving or pushing). Damaged packets are not forwarded and settings that loop back to the input are refused. Every output is off by default. Tried over the loopback address only.
- Live ETI(NI) over TCP in `synwave-muxd` (`eti_tcp_listen`, off by default): every frame with its time stamp to up to 8 connected programs. Tried over the loopback address only.

### Fixed

- A multiplex with DAB (MP2) audio on equal protection at a bit rate that the standard reserves for unequal protection is now refused, and so is DAB+ on unequal protection. `docs/examples/multiplex.conf` uses unequal protection for its DAB service.
- ETI(NI): the time stamp (TIST) is written and read in its place after ETS 300 799, table C.2: one reserved byte `FF` and then the 24 bits of the stamp. It was written one byte early, so equipment following the standard would have read another instant.

### Changed

- The project manifest and the texts of the README files (eight languages) describe what the repository does today in place of calling it a skeleton.
- README (eight languages): the quick facts give the number of automated tests. The list of repositories includes SYNWAVE-IOS.

## [0.0.3] - Multiplex service, EDI transport, time stamps and RDS additions

### Added

- RDS: alternative frequencies (method A), clock-time (4A), Enhanced Other Networks (14A and 14B), radio text A/B flag, traffic flags, a group order that can be set (`rds_sequence`), and new content while the stream runs (`BitStream::update`, `MpxEncoder::update_rds`). Settings `rds_af`, `rds_ct`, `rds_ct_offset`, `rds_eon1_...` to `rds_eon4_...`. Host tests read the groups back from the coded bits (`tests/test_rds_services.cpp`); no receiver has read them.
- Simulated single frequency network (`include/synwave/sfn.hpp`): reading of the time stamps, static delay of each site, late, early, duplicate and missing frames, a simulated clock with holdover, a latched mute and a check against the guard interval, with tests of two sites from a fixed seed (`tests/test_sfn.cpp`). Host model only; nothing is emitted and `synwave-muxd` does not use it.
- `time_holdover_s` in the settings of `synwave-muxd` and `time_reference` in its state file.
- Two network paths for EDI: the output can send every datagram to a second address (`udp2_address`, `udp2_port`) and a UDP input can have a second path (`input2.N`, `redundancy_window`) whose packets are joined, once and in order (`include/synwave/redundancy.hpp`). Plain AF and PFT fragments. Tried on the host and over the loopback address only.
- Sequence and loss statistics of network inputs (`include/synwave/link_stats.hpp`): lost, repeated, late and restarted numbering, and figures for each path, in the state file of `synwave-muxd`.
- Fault injection for the host tests (`include/synwave/fault.hpp`): loss, bursts, repetition, delay, damage and truncation from a fixed seed, and tests of what the two paths and the Reed-Solomon protection recover (`tests/test_edi_redundancy.cpp`).
- Table in `docs/RUNNING.md` of what is and is not implemented of EDI and its protection.
- Multiplex service `synwave-muxd` (`tools/synwave_muxd.cpp`, `include/synwave/service.hpp`, guide in `docs/RUNNING.md`): settings file, one frame every 24 ms, inputs by sub-channel (silence, looped file, EDI over TCP, EDI over UDP with PFT), outputs to ETI, EDI and I/Q files with a size limit, EDI over TCP and UDP (off by default), a state file, clean stop and systemd notification. Simulation only; nothing is transmitted and no receiver has read its output.
- EDI over TCP (`include/synwave/stream.hpp`): a listener for a source, a server that hands the output to its clients and drops a slow one, and the splitting of a stream into AF packets.
- Time stamps: TIST in ETI(NI), the time stamp of the DETI item in EDI, with a TAI-UTC difference set by hand, and an optional check that the system clock is synchronised.
- Optional service information in the FIC: FIG 0/5, 0/7, 0/8, 0/9, 0/10, 0/13 (slideshow), 0/17, 0/18 and 0/19, set in the multiplex configuration and, for announcements, in a control file read while running.
- Host tests for the new signalling, the time stamps and the service (loopback and temporary files only).
- Channel coding of DAB transmission mode I as a reference model on a host (`include/synwave/channel_coding.hpp`, ETSI EN 300 401): energy dispersal, the punctured convolutional code with equal error protection (set A, every bit rate and level) and the coding of the FIC, and time interleaving. Host tests in `tests/test_channel_coding.cpp`.
- OFDM modulator model of mode I (`include/synwave/ofdm.hpp`, ETSI EN 300 401): the common interleaved frame with its padding, the FIC and MSC symbols, the phase reference symbol, QPSK, frequency interleaving, differential modulation and the guard interval, as complex samples in memory at 2.048 MS/s. The host test reads the frames back without noise (`tests/test_ofdm.cpp`). Nothing is emitted, and it has not been compared with a receiver or with other equipment.
- Configuration text of a DAB multiplex (`include/synwave/multiplex_config.hpp`, example in `docs/examples/multiplex.conf`): ensemble, sub-channels and services, with errors that name the line. Host tests in `tests/test_multiplex_config.cpp`.
- PFT layer of DCP (`include/synwave/pft.hpp`, ETSI TS 102 821): fragmentation of AF packets, header CRC, optional transport addresses, Reed-Solomon RS(255,207) protection with interleaving (`include/synwave/rs.hpp`, corrects errors and lost fragments) and reassembly in any order with bounded memory. Host tests in `tests/test_pft.cpp`.
- DAB multiplexer of transmission mode I (`include/synwave/multiplex.hpp`): joins the FIC with the sub-channel data of the main service channel into one logical frame every 24 ms, and writes and checks it as ETI(NI) (ETSI ETS 300 799). Host tests in `tests/test_multiplex.cpp`.
- EDI output (`include/synwave/edi_out.hpp`, ETSI TS 102 693) with optional PFT, and IPv4 UDP sending (`include/synwave/udp.hpp`) that is off by default; settings in `docs/examples/edi_out.conf`. Tested on the host and over the loopback address only.
- Fast Information Channel of a DAB ensemble in transmission mode I (`include/synwave/fic.hpp`, ETSI EN 300 401): FIBs with their CRC, FIG 0/0 with the CIF count, FIG 0/1 (sub-channels with equal error protection, profile A), FIG 0/2 (services and audio components), ensemble and service labels, and a carousel that sends the multiplex configuration every 96 ms and every label within a second. An ensemble that cannot meet that is refused. Host tests in `tests/test_fic.cpp`; nothing has been transmitted.

### Fixed

- The stereo bit of the RDS decoder identification goes with the fourth name segment, not the first. `rds_ta` without `rds_tp` is now refused; without radio text the four name segments follow each other.
- An AF packet without a CRC now keeps its two-byte CRC field, set to 0000, as TS 102 821 clause 6.1 says, in the EDI input reader and the synthetic frame generator. Before, a conforming packet of this kind was rejected for its length.
- The DETI item of the EDI input now follows ETSI TS 102 693: the frame count is FCTH and FCT, the ETI header (STAT, MID, FP, MNSC) is read, RFUD is accepted and the size of the FIC must agree with the transmission mode. Before, a conforming frame was rejected as a bad DETI item.
- The optional TAG items `info`, `nasc` and `frpd` are accepted and ignored instead of rejected as unknown.

### Changed

- README (eight languages) brought up to date from the shared sources: what is here today and the features row of the status table now say what is in the repository.
- With `require_synced_clock = on`, `synwave-muxd` also checks the clock while running and leaves the time stamps out once it has been without its source for longer than `time_holdover_s` (default 0). Before, it only checked at start.
- README (eight languages) brought up to date from the shared sources: the FIC, the DAB multiplexer with ETI and EDI output, PFT with FEC and the current EDI input.

## [0.0.2] - First release

### Added

- Model of the FM stereo composite (MPX) in `include/synwave/mpx.hpp`: left and right audio, 19 kHz pilot, 38 kHz suppressed-carrier difference signal and RDS on 57 kHz locked to the pilot, with a configurable reference deviation (75 kHz at most).
- Basic RDS generator and reader in `include/synwave/rds.hpp`: 26-bit blocks with check words and offset words, differential coding at 1187.5 bit/s, groups 0A (program service name) and 2A (radio text), and a decoder that finds block boundaries and drops groups with a bad block.
- Configuration text for the composite and the RDS data (`include/synwave/mpx_config.hpp`, example in `docs/examples/mux.conf`): sample rate, reference deviation, stereo, audio, pilot and RDS levels, program identification, name, radio text, program type and flags. The defaults are conservative (RDS off) and the levels are validated (pilot 8 to 10 %, total at most the full composite).
- Host tests on synthetic signals: pilot level, stereo separation (60 dB or better), RDS level, groups read back without error from two seconds of composite, largest deviation never above 75 kHz, offset words against the published syndrome table, configuration parsing and limits. Nothing is measured on a transmitter.
- EDI input model (`include/synwave/edi.hpp`, documented in `docs/ARCHITECTURE.md`, settings in `docs/examples/edi.conf`): strict reader of the AF layer (sync, length, sequence, version, CRC-16) and of the TAG items of a frame (protocol, DETI, sub-channel streams), with named rejection reasons, limits on size and item count, and a stream reader that checks the sequence numbers. All limits come from the configuration text.
- Synthetic EDI frame generator (`include/synwave/edi_synth.hpp`): valid frames from a few parameters, building blocks for invalid ones and a seeded random generator.
- Host tests for the EDI input (`tests/test_edi.cpp`): valid frames read back, every kind of rejection, every cut and every flipped bit of a frame rejected, seeded fuzzing, sequence handling and the settings text.
- Host tests for the limits and failure cases of the EDI input (`tests/test_edi_limits.cpp`): exact payload-size and item-count limits, the order of the AF checks, the edges of the version fields, empty and truncated items, DETI variants, sub-channel decoding and the 64-stream edge, stream reader resynchronisation, settings text edge cases (line ends, repeated keys, all-or-nothing on error) and seeded fuzzing with a valid CRC. The item layout is the project's own model and still has to be compared with the published EDI specification; nothing is checked against a real stream.
- Host tests for the limits and failure cases of the composite, the RDS data and the settings text (`tests/test_mpx_limits.cpp`): exact limits and wording of every check, the settings text (numbers, words, line ends, line numbers, all-or-nothing on error), inputs beyond full scale, mono, phase over a long run, the peak with the levels at the full composite, RDS blocks and groups (padding, radio text lengths, flags, group order) and the reader (starting in the middle of a block, bursts of noise, offset C').
- Host tests for samples that are not numbers, control characters in numeric settings and RDS settings that were not validated (`tests/test_mpx_inputs.cpp`).

### Fixed

- Reading `rds_pty` no longer converts a value that is not a number (or is infinite) to an integer before it is refused; the conversion is only done for a good value.
- A left or right audio sample that is not a number is now treated as silence by the composite model; before, it made the composite sample not a number too.
- Numbers in the settings text with a control character (vertical tab, form feed and the like) are now refused; before, the C number readers skipped them, so a value such as a negative number behind a vertical tab was read as a different, positive one.
- The RDS group builder limits radio text to 64 characters and the program type to 0 to 31 when it is given settings that were not validated, so they cannot spill into the segment number, the text flag or the group type.

### Changed

- README (eight languages) regenerated from the shared sources, with the new sections on the MUX inputs and outputs.
- README in eight languages: what the repository holds today (the FM composite and the RDS generator) and its features marked as started.
- The name and e-mail of the author are now in the file headers and in an author section of the README in the eight languages.
- README (eight languages): SYNWAVE-UPDATER added to the related repositories.
- The workflows use the newer pinned versions of the actions they call.

## [0.0.1]

- Repository skeleton: Check of a planned frequency against the FM and DAB target bands; tests.
