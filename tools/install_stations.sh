#!/bin/sh
# =============================================================================
# SYNWAVE - tools/install_stations.sh
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
# The DAB+ streaming stations on Debian or Raspberry Pi OS "trixie", x86-64 or arm64, in one step:
#
#   sudo sh tools/install_stations.sh [--encoder SYNWAVE-ENCODER] [--no-odr] [--no-service]
#   sudo sh install_stations.sh --programs FOLDER [--no-odr] [--no-service]
#
# --programs takes the built programs of FOLDER (the unpacked, verified package of a release): nothing is compiled or
# downloaded from a repository, and the encoder is the one already installed in /opt/synwave/encoder.
#
# It installs ffmpeg, builds synwave-muxd from this folder and synwave-encoderd into /opt/synwave/encoder (from the folder
# of --encoder, else from the SYNWAVE-ENCODER repository unless the encoder already there is new enough) and sets up the
# service synwave-stations, which codes with that encoder. ODR-AudioEnc and ODR-PadEnc are installed beside it from the
# Debian archive (ODR-AudioEnc is in its "non-free" part, because of the licence of the AAC library): the service uses
# them when "encoder = odr" is chosen or when ours is missing or keeps failing. --no-odr leaves them out.
# Settings and stations that are already there are kept. Nothing is transmitted: there is no radio output.
# --no-service stops after the programs (containers, tries without systemd).
set -eu

SERVICE=yes
ODR=yes
ENCODER_SOURCE=
PROGRAMS=
while [ $# -gt 0 ]; do
    case "$1" in
        --no-service) SERVICE=no ;;
        --no-odr) ODR=no ;;
        --encoder) shift; ENCODER_SOURCE="${1:?--encoder needs a folder}" ;;
        --programs) shift; PROGRAMS="${1:?--programs needs a folder}" ;;
        *) echo "usage: install_stations.sh [--encoder FOLDER | --programs FOLDER] [--no-odr] [--no-service]" >&2; exit 2 ;;
    esac
    shift
done
SOURCE="$(cd "$(dirname "$0")/.." && pwd)"
TARGET=/opt/synwave/dab
ENCODER=/opt/synwave/encoder
SETTINGS=/etc/synwave

fail() { echo "install_stations: $1" >&2; exit 1; }
[ "$(id -u)" = 0 ] || fail "run it with sudo"
case "$(uname -m)" in x86_64|aarch64) ;; *) fail "made for x86-64 and arm64" ;; esac
command -v apt-get >/dev/null || fail "made for Debian and Raspberry Pi OS"
. /etc/os-release
[ "${VERSION_CODENAME:-}" = trixie ] || fail "made for Debian or Raspberry Pi OS trixie (this is ${VERSION_CODENAME:-unknown})"
[ -z "$ENCODER_SOURCE" ] || [ -f "$ENCODER_SOURCE/tools/synwave_encoderd.cpp" ] || fail "$ENCODER_SOURCE is not SYNWAVE-ENCODER"
if [ -n "$PROGRAMS" ]; then
    [ -z "$ENCODER_SOURCE" ] || fail "--programs compiles nothing: it does not go with --encoder"
    PROGRAMS="$(cd "$PROGRAMS" && pwd)"
    for name in synwave-muxd libsynwave-leveller.so synwave_stations.py stations.example.json; do
        [ -f "$PROGRAMS/$name" ] || fail "$PROGRAMS has no $name"
    done
fi

export DEBIAN_FRONTEND=noninteractive
apt-get update
available() { apt-cache policy "$1" | grep -q 'Candidate: [0-9]'; }
if [ "$ODR" = yes ] && ! available odr-audioenc; then
    echo "install_stations: adding the non-free part of Debian trixie for odr-audioenc"
    apt-get install -y --no-install-recommends debian-archive-keyring
    # The same key file the system already names for Debian, or apt refuses to read the list.
    KEYRING="$(sed -n 's/^Signed-By: *\([^ ]*debian-archive-keyring[^ ]*\)$/\1/p' /etc/apt/sources.list.d/*.sources 2>/dev/null | head -n 1)"
    [ -n "$KEYRING" ] || KEYRING=/usr/share/keyrings/debian-archive-keyring.gpg
    cat > /etc/apt/sources.list.d/synwave-nonfree.sources <<EOF
Types: deb
URIs: http://deb.debian.org/debian
Suites: trixie
Components: non-free
Signed-By: $KEYRING
EOF
    apt-get update
fi
apt-get install -y --no-install-recommends ca-certificates python3 ffmpeg alsa-utils
[ -n "$PROGRAMS" ] || apt-get install -y --no-install-recommends cmake g++ make git
[ "$ODR" = no ] || apt-get install -y --no-install-recommends odr-audioenc odr-padenc

BUILD="$(mktemp -d)"
trap 'rm -rf "$BUILD"' EXIT
if [ -n "$PROGRAMS" ]; then
    COMPILED="$PROGRAMS"
    SCRIPTS="$PROGRAMS"
    EXAMPLE="$PROGRAMS/stations.example.json"
else
    COMPILED="$BUILD"
    SCRIPTS="$SOURCE/tools"
    EXAMPLE="$SOURCE/docs/examples/stations.example.json"
    cmake -S "$SOURCE" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release
    cmake --build "$BUILD" --target synwave-muxd synwave-leveller -j 2
fi

# Whether the encoder that is installed knows what the services ask for.
encoder_is_current() {
    [ -x "$ENCODER/synwave-encoderd" ] || return 1
    printf 'source = silence\nchannel_mode = mono\npsy_model = tuned\n' > "$BUILD/probe.conf"
    "$ENCODER/synwave-encoderd" --config "$BUILD/probe.conf" --check >/dev/null 2>&1
}

build_encoder() {
    FROM="$ENCODER_SOURCE"
    if [ -z "$FROM" ]; then
        FROM="$BUILD/SYNWAVE-ENCODER"
        git clone -q --depth 1 https://github.com/JuanenRac/SYNWAVE-ENCODER.git "$FROM" || return 1
    fi
    cmake -S "$FROM" -B "$BUILD/encoder" -DCMAKE_BUILD_TYPE=Release &&
        cmake --build "$BUILD/encoder" --target synwave-encoderd -j 2 &&
        install -d -m 755 "$ENCODER" &&
        install -m 755 "$BUILD/encoder/synwave-encoderd" "$ENCODER/"
}

if [ -n "$PROGRAMS" ]; then
    if ! encoder_is_current; then
        [ "$ODR" = yes ] || fail "synwave-encoderd is not installed in $ENCODER and ODR-AudioEnc was left out (--no-odr)"
        echo "install_stations: WARNING: synwave-encoderd is not installed; the stations are coded with ODR-AudioEnc" >&2
    fi
elif [ -n "$ENCODER_SOURCE" ] || ! encoder_is_current; then
    if ! build_encoder; then
        [ "$ODR" = yes ] || fail "synwave-encoderd could not be built and ODR-AudioEnc was left out (--no-odr)"
        echo "install_stations: WARNING: synwave-encoderd could not be built; the stations are coded with ODR-AudioEnc" >&2
    fi
fi

install -d -m 755 "$TARGET"
# The settings folder of an installed server keeps the permissions it has.
[ -d "$SETTINGS" ] || install -d -m 755 "$SETTINGS"
install -m 755 "$COMPILED/synwave-muxd" "$TARGET/"
install -m 644 "$COMPILED/libsynwave-leveller.so" "$TARGET/"
for name in chain_audio.py chain_cpu.py chain_network.py synwave_stations.py station_audio.py station_languages.py station_leveller.py station_model.py station_net.py station_text.py synwave_chain.py; do
    install -m 644 "$SCRIPTS/$name" "$TARGET/"
done
install -m 644 "$EXAMPLE" "$TARGET/"
[ "$SERVICE" = yes ] || { echo "install_stations: programs in $TARGET (no service)"; exit 0; }

getent group synwave-dab >/dev/null || groupadd --system synwave-dab
id synwave-dab >/dev/null 2>&1 || useradd --system --gid synwave-dab --no-create-home --shell /usr/sbin/nologin synwave-dab
if [ ! -f "$SETTINGS/stations.conf" ]; then
    cat > "$SETTINGS/stations.conf" <<EOF
# SYNWAVE DAB+ streaming stations (docs/STATIONS.md). The stations themselves are in /var/lib/synwave-stations.
data_dir = /var/lib/synwave-stations
statistics_file = /run/synwave-stations/statistics.json
token_file = $SETTINGS/stations-token
seed_file = $TARGET/stations.example.json
mux_program = $TARGET/synwave-muxd
listen = 127.0.0.1:8480
ensemble_label = SYNWAVE TEST
ensemble_short_label = SYNWAVE
channel = 12B
# The audio output that plays the station chosen to be heard (aplay -L lists them).
monitor_device = default
EOF
    chmod 644 "$SETTINGS/stations.conf"
fi
if [ ! -f "$SETTINGS/stations-token" ]; then
    (umask 027; python3 -c 'import secrets; print(secrets.token_urlsafe(32))' > "$SETTINGS/stations-token")
    chown root:synwave-dab "$SETTINGS/stations-token"
    chmod 640 "$SETTINGS/stations-token"
fi

cat > /etc/systemd/system/synwave-stations.service <<EOF
[Unit]
Description=SYNWAVE DAB+ streaming stations (encoder and multiplexer, no radio output)
After=network-online.target time-sync.target sound.target
Wants=network-online.target

[Service]
ExecStart=/usr/bin/python3 $TARGET/synwave_stations.py --config $SETTINGS/stations.conf
User=synwave-dab
Group=synwave-dab
SupplementaryGroups=audio
StateDirectory=synwave-stations
StateDirectoryMode=0750
RuntimeDirectory=synwave-stations
RuntimeDirectoryMode=0755
Restart=always
RestartSec=3
TimeoutStopSec=30
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes

[Install]
WantedBy=multi-user.target
EOF
# The server of this computer, when it is installed or once it is: where the stations are and the key to them.
install -d -m 755 /etc/systemd/system/synwave-server.service.d
cat > /etc/systemd/system/synwave-server.service.d/stations.conf <<EOF
[Service]
SupplementaryGroups=synwave-dab
Environment=SYNWAVE_STATIONS_URL=http://127.0.0.1:8480
Environment=SYNWAVE_STATIONS_TOKEN_FILE=$SETTINGS/stations-token
Environment=SYNWAVE_DAB_CHAIN_FILE=/run/synwave-stations/statistics.json
EOF
systemctl daemon-reload
systemctl enable synwave-stations.service
systemctl restart synwave-stations.service
systemctl try-restart synwave-server.service || true
sleep 5
systemctl --no-pager --lines=10 status synwave-stations.service || fail "the service did not start: journalctl -u synwave-stations"
echo "install_stations: done. Stations API on 127.0.0.1:8480 (token in $SETTINGS/stations-token)"
