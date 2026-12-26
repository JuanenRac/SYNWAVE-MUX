# Streaming stations into a DAB+ multiplex

`tools/synwave_stations.py` takes streaming radio stations and makes one DAB+ multiplex of them, with ETI and EDI as
outputs. It is software on a computer: **there is no radio output** and it has not been tried on SYNWAVE hardware or
with a receiver.

For each station it:

- takes a stream (Icecast or Shoutcast, MP3, AAC or Ogg, a `.pls` or `.m3u` playlist or HLS), a backup address and a
  fallback file, and plays silence with an alarm when nothing sounds; the first address is taken back once it sounds
  again;
- evens the loudness towards -23 LUFS (EBU R 128) with our own [leveller](#loudness) or with loudnorm of ffmpeg,
  which can be switched off for each station;
- measures peak and RMS of both channels;
- encodes DAB+ (and DAB) with **synwave-encoderd**, the encoder of SYNWAVE-ENCODER; **ODR-AudioEnc** with
  **ODR-PadEnc** (programs of Opendigitalradio, from the Debian archive, not part of this repository) or a command of
  your own can be chosen instead ([encoder](#which-encoder));
- sends the title of the stream as dynamic label (else the text of the station) and its logo as a slide.

## Which encoder

| `encoder` | What codes the stations |
|---|---|
| `synwave` (as shipped) | `synwave-encoderd`; it takes the audio on a loopback port of its own (`encoder_input_port_base` + station, 9301 on) and sends EDI to the multiplexer |
| `odr` | ODR-AudioEnc and ODR-PadEnc |
| `custom` | your own command (`encoder_command`) |
| `none` | nothing; only external encoders |

A station can ask for `synwave` or `odr` with its field `encoder` (empty: the general one), and `PUT /encoder`
`{"encoder": "synwave", "odr" or ""}` chooses the general one while the service runs (kept with the stations; `""` goes
back to the settings file). With `encoder_fallback = on` (as shipped) a station whose encoder is ours goes over to
ODR-AudioEnc when `synwave-encoderd` is not installed, or when it has ended or stood still three times in a row; the
station then has the alarm `ENCODER_FALLBACK` with `reason` `not_installed` or `failed`, and `GET /status` says
`encoder_in_use` for each station, `encoders` with what is installed and `encoder_capabilities`: for each encoder its codings, channel modes, bit rates and options. A station coded by synwave-encoder may set `psy_model` (`improved`, `classic` or `tuned`; empty: the encoder's own choice). DAB+ in mono above 144 kbit/s is only taken by synwave-encoder. It stays on ODR-AudioEnc until the station or
the encoder is changed or the service starts again.

Ours codes AAC LC, with SBR up to 80 kbit/s (as ODR-AudioEnc does by itself) and above that with `sbr = true`, parametric
stereo only when chosen, and Layer II for DAB. Its label and slides go in the same way. It has been checked with software
decoders only, and AAC may be covered by patents (see SYNWAVE-ENCODER). The figures of the sound of both encoders differ:
switching is not inaudible.

## Loudness

With `loudness` on (as shipped) a station is brought towards -23 LUFS, with no true peak over -2 dBTP, by one of two
levellers:

| `leveller` | What it is |
|---|---|
| `synwave` (as shipped) | our own, a library inside the service (`include/synwave/leveller.hpp`): no program and no copy of the audio besides the decoding |
| `loudnorm` | the loudnorm filter of ffmpeg, in the ffmpeg that decodes the station; it works at 192 kHz and takes much more processor time |

Ours measures the loudness of ITU-R BS.1770 with its gates over the last ten seconds and moves the gain slowly (faster in
the first three seconds and when a much louder passage arrives), so it changes the dynamics of a programme less than
loudnorm does, and on a programme whose level jumps it is further from the target for some seconds. It looks 400 ms ahead,
amplifies at most 30 dB and never silence (under -60 dBFS), and limits peaks measured between samples.

A station may name its own with the field `leveller` (empty: the general one). `PUT /leveller`
`{"leveller": "synwave", "loudnorm" or ""}` chooses the general one while the service runs (kept with the stations; `""`
goes back to the settings file); the sources of the stations that change are opened again. When the library is not
installed, `leveller_fallback = on` (as shipped) takes loudnorm and `off` leaves the loudness as it is; in both cases the
station has the alarm `LEVELLER_FALLBACK` with `reason` `not_installed`. `GET /status` answers `leveller` (the general
one), `levellers` (which are available), `loudness_target` and, for each station, `leveller` (asked for) and
`leveller_in_use` (empty: not levelled).

The workflow `Stations` compares both on the same programmes with the ebur128 meter of ffmpeg and measures the processor
time of twelve stations (`tests/e2e_leveller.py`); its figures are those of the runner, not of a CM5.

## Languages

`language` of a station is a code of ETSI TS 101 756 (0: not stated; 10, Spanish, when not written). `GET /status` lists
in `languages` all of them, `{"code", "tag", "name"}`: the number, the BCP 47 tag (empty where there is none) and the
English name, so that a client can offer them with their names in the language of its interface.

## Addresses of the streams

The address of a station, and everything a server answers with (redirections, the entries of a playlist, the segments of
HLS, the logo), is not trusted. Only `http` and `https` are followed, never a file, and only to addresses of the
internet: a server of your own network or of this computer has to be named in `private_networks`, else the station stays
silent with the alarm `BLOCKED`. The name is resolved once and the connection goes to the address that was checked.
ffmpeg, which reads HLS and odd servers, goes through a small proxy of the service on the loopback address that applies
the same rule.

## Certificates of https addresses

The certificate of an `https` address has to be good: each station has its switch `tls_verify` (on as shipped, the same
rule as `tls_verify.N` of the DAB chain). With it on, a certificate that is self-signed, expired or of another name gives
silence and the alarm `CERTIFICATE`; the address is never read without the check instead. With `tls_verify: false` that
station accepts any server that answers, also for its logo. The other stations are not affected. It covers the backup
address too.

**HLS over https is admitted with a warning:** only the certificate of the address that is written (and of its
redirections) is checked, not that of the further addresses the playlist names (other playlists, segments). `GET /status`
says for each station in `tls` what is checked: `verified`, `address_only` (HLS), `off` or `none` (no `https` address), and
`tls_switch: true` that stations take `tls_verify`.

## When a source fails

- The next source is taken at once (backup, then fallback file). When none sounds, silence goes out and all of them are
  tried again after `retry_s`; the wait doubles up to `retry_max_s`, and starts again after ten seconds of audio.
- While another source plays, the first one is tried beside it after `probe_s`, doubling up to `probe_max_s`.
- A playlist with several entries gives the next one at each new try.
- A live stream runs on the clock of its server. The audio that waits is held near the level it had at the start by
  leaving out or repeating one sample of a 24 ms block now and then (under 0.1 %). HLS and files are read at the pace of
  the output and need none of this.
- An encoder that takes no audio for ten seconds is started again.

## Titles and logos

Titles come from ICY metadata (UTF-8, ISO Latin 1 or Windows 1252) or from the comments of an Ogg stream. The label on
air uses the EBU Latin set of DAB: a character outside it loses its accent or takes a plain form, else it is left out,
and a title written mostly in another script gives way to the text of the station. It has at most 128 characters; the
title in the status stays as it came. A logo is laid on white and sent as a JPEG of 320x240 under 50 kB; one that did
not arrive is asked for again after five minutes.

## Install

On Debian or Raspberry Pi OS trixie, x86-64 or arm64:

```sh
git clone https://github.com/JuanenRac/SYNWAVE-MUX.git
sudo sh SYNWAVE-MUX/tools/install_stations.sh
```

It builds `synwave-muxd` and `synwave-encoderd` (into `/opt/synwave/encoder`; `--encoder FOLDER` takes the sources of
SYNWAVE-ENCODER from a folder instead of cloning them) and installs ODR-AudioEnc beside it as the other choice and the
fallback; `--no-odr` leaves ODR out.

A release package carries the same installer with the programs already built: unpacked after its checksum and signature are
verified, `sudo sh install_stations.sh --programs .` sets up the service with no compiler and uses the encoder already
installed in `/opt/synwave/encoder`. The one command of SYNWAVE-OS (`update_cm5.py`) does those checks by itself.

The service `synwave-stations` starts with ten example stations for **laboratory tests only**
(`docs/examples/stations.example.json`). Their audio and logos belong to their broadcasters: do not pass them on and do
not transmit them.

## Settings (`/etc/synwave/stations.conf`)

| Key | Default | Meaning |
|---|---|---|
| `ensemble_label`, `ensemble_short_label` | SYNWAVE TEST, SYNWAVE | name of the multiplex |
| `ensemble_id`, `ecc` | E5F0, E2 | laboratory identifiers of Spain; a real multiplex uses the ones it was given |
| `lto_half_hours` | auto | local time offset from UTC |
| `encoder_fallback`, `encoderd_program`, `encoder_input_port_base` | on, synwave-encoderd, 9301 | [which encoder](#which-encoder) |
| `encoder`, `encoder_command` | synwave | `synwave`, `odr`, `custom` or `none`; a command of your own takes `{bitrate}`, `{port}`, `{id}`, `{dls}`, `{slides}`, `{sbr}`, `{ps}`, `{channels}`, `{channel_mode}`, `{codec}` |
| `private_networks` | (none) | addresses or networks outside the internet that streams may come from, such as `192.168.1.0/24, 127.0.0.1` |
| `retry_s`, `retry_max_s` | 2, 120 | seconds before the sources are tried again, doubling up to the maximum |
| `probe_s`, `probe_max_s` | 30, 300 | the same for the first address while another source plays |
| `stall_s`, `dead_air_s` | 8, 30 | seconds without data, or of silence, before a source is left |
| `monitor_device` | default | audio output that plays the station chosen to be heard |
| `leveller`, `leveller_fallback` | synwave, on | [loudness](#loudness) |
| `leveller_library` | (beside the service) | file of the library of our leveller |
| `eti_tcp_listen`, `edi_tcp_listen` | 127.0.0.1:9101, 9100 | live ETI(NI) and EDI for programs that connect |
| `edi_udp` | (off) | `address:port` to send EDI over UDP |
| `channel` | 12B | channel written down for a modulator; nothing here drives one |
| `write_eti_file`, `write_edi_file` | off, off | whether ETI and EDI are also written to files |

`data_dir/chain/out.eti` and `out.edi` are the outputs on disk. They are off as shipped: written all the time, about
520 kB each second for a full multiplex, which wears an SD card. Switch them on when something reads them:
`write_eti_file = on` and `write_edi_file = on`, or `PUT /files` with `{"eti": true, "edi": true}` (kept with the
stations; it wins over the settings file). Each file is started again at 100 MB and one earlier file is kept as `.1`: up
to 400 MB in all. The live outputs over TCP and UDP do not depend on them. Changing it restarts the multiplexer. The files
that were already written stay.

## API

On the loopback address, every request with `Authorization: Bearer <token of token_file>`:

| Request | What it does |
|---|---|
| `GET /status` | ensemble, stations, what each one plays, levels, title, alarms, capacity, saved multiplexes, state of the multiplexer |
| `GET /levels` | only the levels (and the stream under test), small enough to be asked many times each second |
| `PUT /ensemble` | `label`, `short_label`, `id` (EId), `ecc` |
| `POST /stations`, `PUT /stations/N`, `DELETE /stations/N` | add, change, remove |
| `POST /order` `{"ids": [...]}` | order of the services; every station once |
| `PUT /encoder` `{"encoder": "synwave", "odr" or ""}` | [general encoder](#which-encoder) |
| `PUT /leveller` `{"leveller": "synwave", "loudnorm" or ""}` | [general loudness leveller](#loudness) |
| `POST /output` `{"running": true or false}` | start or stop the multiplexer and the encoders |
| `PUT /files` `{"eti": true or false, "edi": true or false}` | write ETI and EDI to files or not; what is not named stays. `GET /status` answers `files` |
| `POST /setups` `{"action": ..., "name": ...}` | `save`, `load`, `delete`, `duplicate` (with `to`) or `new` (empty); `overwrite` to replace |
| `POST /preview` `{"url": ...}` (with `tls_verify` if wanted), `{"station": N}` or `{}` | measure a stream for a minute without adding it, or stop |
| `PUT`, `GET`, `DELETE /stations/N/logo` | picture given by hand (PNG, JPEG, GIF or WebP) |
| `GET /listen/N` | the audio of a station (0: the stream under test): 16 bit PCM, 48 kHz, stereo |
| `POST /monitor` `{"station": N or null}` | play it on the audio output of this computer |
| `PUT /network` `{"zmq_enabled", "watch_multiplex", "destinations"}` | [network settings](#network-settings); what is not named stays |

A station has `name`, `label` (16 characters without accents), `short_label`, `url`, `backup_url`, `fallback_file` (a
file name in `data_dir/media`), `text`, `genre` (programme type 0 to 31), `language` (code of ETSI TS 101 756, 10 is
Spanish), `sid` (four hexadecimal digits), `codec` (`dab+`, or `dab` for MPEG-1 Layer II), `bitrate_kbps` (96),
`protection` (1 to 4, 1 the strongest, 3 as shipped), [`encoder`](#which-encoder) (empty), `loudness`,
[`leveller`](#loudness) (empty), `enabled`, `logo_from_stream`, `sbr` (false),\n[`channel_mode`](#channel-mode) (`stereo`) and [`external_encoder`](#an-external-encoder) (empty: off) and
[`tls_verify`](#certificates-of-https-addresses) (true).
DAB (MPEG Layer II) stations take unequal error protection 1 to 4 (112 kbit/s has no level 1), with the capacity units of the standard's table. For DAB+, capacity units for each 8 kbit/s: 12, 8, 6 or 4 with 1-A to 4-A, of 864. With 3-A a station of 96 kbit/s takes 72, so
twelve fit. A multiplex takes at most 32 stations: 24 fit at 48 kbit/s and 32 at 32 kbit/s (3-A). DAB (Layer II, stereo) takes 64, 96, 112, 128, 160 or 192 kbit/s and has no SBR.

A refused request answers 400 with `field`, `code`, `params` and `message`.

**What interrupts the output.** A change of the ensemble, of the order, of labels, programme type, language, bit rate,
codec or protection, adding, removing or loading restarts the multiplexer: the ETI and EDI outputs stop for a few
seconds (with `watch_multiplex` on, not for labels, programme type, language and the name of the ensemble). A change of\naddress, text, loudness or channel mode restarts only the audio of that station. Stations changed through the API
are applied at once; a saved multiplex is a copy and changes only when it is saved again.

**Levels** are measured on the decoded audio that goes to the encoder (after loudness levelling): peak of the last
120 ms, RMS of about 0.3 s, peak held 1.5 s, full scale mark of 2 s. A station without audio has none.

## Channel mode

| `codec` | `channel_mode` |
|---|---|
| `dab+` | `stereo`, `mono`, `parametric_stereo` |
| `dab` (MPEG Layer II) | `stereo`, `joint_stereo`, `dual_mono` (left and right as two separate sounds), `mono` |

`stereo` is the default. `mono` sends the mean of both channels to the encoder; listening and the meters stay in stereo.
**Parametric stereo is only used when it is chosen** (`parametric_stereo`, HE-AAC v2, meant for low bit rates), at any
bit rate. `GET /status` says in `channel_modes` what the configured encoder takes: all of them with `encoder = synwave` or `odr` or a
command with `{channel_mode}`; `stereo` and `mono` with a command that only has `{channels}`; the field is absent with
any other command or `encoder = none`, and such a change is refused.

## HE-AAC (SBR)

DAB+ at 48 kbit/s or less is always coded with SBR (HE-AAC), in mono or stereo, whatever `sbr` says. Above that,
`sbr = false` (as shipped) leaves the choice to the encoder by bit rate (SBR from 56 to 80 kbit/s, AAC LC from 88) and
`sbr = true` asks for SBR. It has only been checked by reading what the encoder writes, not with a receiver.

A command of your own gets `{sbr}` (1 or 0: SBR wanted), `{ps}` (1 only with `parametric_stereo`), `{channels}` (1 or 2,
also the channels of the PCM it receives) and `{channel_mode}`, and must act on them. `GET /status` says
`sbr_available: true` with `encoder = synwave` or `odr`, or with a command that has `{sbr}`; else the value is stored and not used.

## An external encoder

`external_encoder` of a station is empty (off) or `zmq:ADDRESS:PORT`, `tcp:ADDRESS:PORT` or `udp:ADDRESS:PORT`: the
multiplexer then listens there for an encoder that you run yourself, and this service starts none for it. `zmq` takes
what ODR-AudioEnc publishes with `-o tcp://ADDRESS:PORT`; `tcp` and `udp` take EDI. It has to send at the bit rate and
codec of the station; label and slide are its own. A station needs no stream address then. The audio does not pass
through this service: `on_air` is `external`, there are no levels, and it cannot be listened to. `zmq` also needs
`zmq_enabled` in the network settings (alarm `ZMQ_OFF`); a port this service uses gives `port_taken` or the alarm
`PORT_TAKEN`; `MUX_INPUT` says that nothing arrives. In those cases the rest of the multiplex goes on. There is no
authentication or encryption on these inputs: listen on the loopback or on a network you trust.

## Network settings

`PUT /network` with any of these, kept with the stations (not part of a saved multiplex); all off as shipped:

| Field | Meaning |
|---|---|
| `zmq_enabled` | ZeroMQ inputs of external encoders |
| `watch_multiplex` | a change of names and other service information is taken without stopping the outputs |
| `destinations` | up to 16 of `{"id": 1-16, "kind": "udp" or "tcp", "address": IPv4, "port", "pft", "fec": 0-5 or null, "enabled"}`; `pft` and `fec` with UDP only |

Writing them starts the multiplexer again. `GET /status` answers `network`, `external_inputs` (`zmq`, `tcp`, `udp`) and
`outputs`: `eti_file`, `edi_file`, `eti_tcp_listen`, `edi_tcp_listen` and `edi_udp` (`edi_udp` of the settings file and
every enabled UDP destination, separated by commas), each empty when not set.

Alarms: `BACKUP`, `FILE` (another source is playing), `SILENCE` (nothing sounds), `DEAD_AIR` (the source sends silence),
`ENCODER`, `ENCODER_FALLBACK`, `LEVELLER_FALLBACK`, `MUX_INPUT`, `CHAIN`, `ZMQ_OFF`, `PORT_TAKEN`, `BLOCKED` (the address is not allowed) and `CERTIFICATE`
(bad certificate of an `https` address).

## Long run

The workflow `Soak` runs ten synthetic stations on Debian trixie on arm64 with sources that drop, answer errors, stall,
send silence and drift, and writes the CPU time and the memory of all the programs in its summary (`tests/soak_stations.py`;
the length is chosen when it is started by hand). The figures are those of the runner, not of a CM5.
