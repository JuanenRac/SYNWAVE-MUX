# Streaming stations into a DAB+ multiplex

`tools/synwave_stations.py` takes streaming radio stations and makes one DAB+ multiplex of them, with ETI and EDI as
outputs. It is software on a computer: **there is no radio output** and it has not been tried on SYNWAVE hardware or
with a receiver.

For each station it:

- takes a stream (Icecast or Shoutcast, a playlist or HLS), a backup address and a fallback file, and plays silence with
  an alarm when nothing sounds; the first address is taken back once it sounds again;
- evens the loudness towards -23 LUFS (EBU R 128), which can be switched off for each station;
- measures peak and RMS of both channels;
- encodes DAB+ with **ODR-AudioEnc** and **ODR-PadEnc** (programs of Opendigitalradio, installed from the Debian
  archive and not part of this repository), or with a command of your own (`encoder = custom`);
- sends the title of the stream as dynamic label (else the text of the station) and its logo as a slide.

## Install

On Debian or Raspberry Pi OS trixie, x86-64 or arm64:

```sh
git clone https://github.com/JuanenRac/SYNWAVE-MUX.git
sudo sh SYNWAVE-MUX/tools/install_stations.sh
```

The service `synwave-stations` starts with ten example stations for **laboratory tests only**
(`docs/examples/stations.example.json`). Their audio and logos belong to their broadcasters: do not pass them on and do
not transmit them.

## Settings (`/etc/synwave/stations.conf`)

| Key | Default | Meaning |
|---|---|---|
| `ensemble_label`, `ensemble_short_label` | SYNWAVE TEST, SYNWAVE | name of the multiplex |
| `ensemble_id`, `ecc` | E5F0, E2 | laboratory identifiers of Spain; a real multiplex uses the ones it was given |
| `lto_half_hours` | auto | local time offset from UTC |
| `encoder`, `encoder_command` | odr | `odr`, `custom` or `none`; a command of your own takes `{bitrate}`, `{port}`, `{id}`, `{dls}`, `{slides}` |
| `monitor_device` | default | audio output that plays the station chosen to be heard |
| `eti_tcp_listen`, `edi_tcp_listen` | 127.0.0.1:9101, 9100 | live ETI(NI) and EDI for programs that connect |
| `edi_udp` | (off) | `address:port` to send EDI over UDP |
| `channel` | 12B | channel written down for a modulator; nothing here drives one |

`data_dir/chain/out.eti` and `out.edi` are the outputs on disk (each is started again at 100 MB).

## API

On the loopback address, every request with `Authorization: Bearer <token of token_file>`:

| Request | What it does |
|---|---|
| `GET /status` | stations, what each one plays, levels, title, alarms, state of the multiplexer |
| `POST /stations`, `PUT /stations/N`, `DELETE /stations/N` | add, change, remove |
| `PUT`, `GET`, `DELETE /stations/N/logo` | picture given by hand (PNG, JPEG, GIF or WebP) |
| `GET /listen/N` | the audio of a station: 16 bit PCM, 48 kHz, stereo |
| `POST /monitor` `{"station": N or null}` | play it on the audio output of this computer |

A station has `name`, `label` (16 characters without accents), `short_label`, `url`, `backup_url`, `fallback_file` (a
file name in `data_dir/media`), `text`, `genre` (programme type 0 to 31), `language` (code of ETSI TS 101 756, 10 is
Spanish), `sid` (four hexadecimal digits), `bitrate_kbps` (96), `loudness`, `enabled` and `logo_from_stream`. With equal
protection 3-A a station of 96 kbit/s takes 72 of the 864 capacity units, so twelve fit.

Alarms: `BACKUP`, `FILE` (another source is playing), `SILENCE` (nothing sounds), `DEAD_AIR` (the source sends silence),
`ENCODER`, `MUX_INPUT` and `CHAIN`.
