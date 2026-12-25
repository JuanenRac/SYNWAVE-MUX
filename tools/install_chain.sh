#!/bin/sh
# =============================================================================
# SYNWAVE - tools/install_chain.sh
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
# The DAB chain (synwave_chain.py, synwave-muxd and synwave-encoderd) on Debian or Raspberry Pi OS "trixie", x86-64 or
# arm64 (Compute Module 5), in one step:
#
#   sudo sh tools/install_chain.sh [--encoder SYNWAVE-ENCODER] [--multiplexes N] [--no-service]
#
# --multiplexes N (1 to 4, 1 when left out) also writes the settings of further multiplexes, each with a service
# synwave-chain@2 to @4 of its own. Every service stays off until it is enabled.
#
# It installs ffmpeg and alsa-utils for the aac: and mp2: sources, builds synwave-muxd from this folder and puts it with
# the service scripts in /opt/synwave/dab, and builds synwave-encoderd into /opt/synwave/encoder, where the chain service
# finds it: from the folder of --encoder, else from the SYNWAVE-ENCODER repository unless the encoder already there is
# new enough. Settings that are already there are kept. The service is installed but left OFF; nothing is transmitted.
# --no-service leaves the systemd unit out (containers, tries without systemd).
set -eu

SERVICE=yes
ENCODER_SOURCE=
MULTIPLEXES=1
while [ $# -gt 0 ]; do
    case "$1" in
        --no-service) SERVICE=no ;;
        --encoder) shift; ENCODER_SOURCE="${1:?--encoder needs a folder}" ;;
        --multiplexes) shift; MULTIPLEXES="${1:?--multiplexes needs a number}" ;;
        *) echo "usage: install_chain.sh [--encoder FOLDER] [--multiplexes N] [--no-service]" >&2; exit 2 ;;
    esac
    shift
done
case "$MULTIPLEXES" in 1|2|3|4) ;; *) echo "install_chain: --multiplexes is 1 to 4" >&2; exit 2 ;; esac
SOURCE="$(cd "$(dirname "$0")/.." && pwd)"
TARGET=/opt/synwave/dab
ENCODER=/opt/synwave/encoder
SETTINGS=/etc/synwave

fail() { echo "install_chain: $1" >&2; exit 1; }
[ "$(id -u)" = 0 ] || fail "run it with sudo"
case "$(uname -m)" in x86_64|aarch64) ;; *) fail "made for x86-64 and arm64" ;; esac
command -v apt-get >/dev/null || fail "made for Debian and Raspberry Pi OS"
. /etc/os-release
[ "${VERSION_CODENAME:-}" = trixie ] || fail "made for Debian or Raspberry Pi OS trixie (this is ${VERSION_CODENAME:-unknown})"
[ -z "$ENCODER_SOURCE" ] || [ -f "$ENCODER_SOURCE/tools/synwave_encoderd.cpp" ] || fail "$ENCODER_SOURCE is not SYNWAVE-ENCODER"

export DEBIAN_FRONTEND=noninteractive
apt-get update
apt-get install -y --no-install-recommends ca-certificates python3 ffmpeg alsa-utils cmake g++ make git

BUILD="$(mktemp -d)"
trap 'rm -rf "$BUILD"' EXIT

# Whether the encoder that is installed knows the channel modes and Layer II that the chain asks for.
encoder_is_current() {
    [ -x "$ENCODER/synwave-encoderd" ] || return 1
    printf 'source = silence\nchannel_mode = mono\npsy_model = tuned\n' > "$BUILD/probe.conf"
    "$ENCODER/synwave-encoderd" --config "$BUILD/probe.conf" --check >/dev/null 2>&1
}

if [ -n "$ENCODER_SOURCE" ] || ! encoder_is_current; then
    if [ -z "$ENCODER_SOURCE" ]; then
        ENCODER_SOURCE="$BUILD/SYNWAVE-ENCODER"
        git clone -q --depth 1 https://github.com/JuanenRac/SYNWAVE-ENCODER.git "$ENCODER_SOURCE"
    fi
    cmake -S "$ENCODER_SOURCE" -B "$BUILD/encoder" -DCMAKE_BUILD_TYPE=Release
    cmake --build "$BUILD/encoder" --target synwave-encoderd -j 2
    install -d -m 755 "$ENCODER"
    install -m 755 "$BUILD/encoder/synwave-encoderd" "$ENCODER/"
fi
cmake -S "$SOURCE" -B "$BUILD/mux" -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD/mux" --target synwave-muxd -j 2

install -d -m 755 "$TARGET"
install -m 755 "$BUILD/mux/synwave-muxd" "$TARGET/"
for name in synwave_chain.py chain_audio.py chain_cpu.py chain_network.py; do
    install -m 644 "$SOURCE/tools/$name" "$TARGET/"
done

[ -d "$SETTINGS" ] || install -d -m 755 "$SETTINGS"
[ -f "$SETTINGS/chain-multiplex.conf" ] || install -m 644 "$SOURCE/docs/examples/multiplex.conf" "$SETTINGS/chain-multiplex.conf"
# Where the audio files chosen from another program (apply_file) are put.
[ -d /srv/synwave/audio ] || install -d -m 755 /srv/synwave /srv/synwave/audio
if [ ! -f "$SETTINGS/chain.conf" ]; then
    cat > "$SETTINGS/chain.conf" <<EOF
# SYNWAVE DAB chain (docs/RUNNING.md; every key in docs/examples/chain.conf). Nothing is transmitted.
multiplex_file = chain-multiplex.conf
data_dir = /var/lib/synwave-chain
statistics_file = /run/synwave-chain/statistics.json
encoder_port_base = 9500
audio_dir = /srv/synwave/audio

# The sources. Real audio, for example:
#   source.1 = aac:https://radio.example/stream
#   source.1 = aac:file:/srv/audio/programme.mp3
#   source.1 = aac:alsa:plughw:1,0
#   source.5 = mp2:file:/srv/audio/programme.wav
source.1 = silence
source.5 = none

# ETI and EDI for programs of this computer only.
mux.eti_tcp_listen = 127.0.0.1:9411
mux.edi_tcp_listen = 127.0.0.1:9410
EOF
    chmod 644 "$SETTINGS/chain.conf"
fi

python3 -B "$TARGET/synwave_chain.py" --config "$SETTINGS/chain.conf" --check || fail "the settings in $SETTINGS/chain.conf are refused"

# Further multiplexes: settings, folders and ports of their own (the first one is left as it is).
N=2
while [ "$N" -le "$MULTIPLEXES" ]; do
    STEP=$((N - 1))
    if [ ! -f "$SETTINGS/chain-multiplex-$N.conf" ]; then
        sed -e "s/^id = 4FFF$/id = 4FF$(printf '%X' $((15 - STEP)))/" -e "s/^label = SYNWAVE Lab$/label = SYNWAVE Lab $N/" \
            "$SOURCE/docs/examples/multiplex.conf" > "$SETTINGS/chain-multiplex-$N.conf"
        chmod 644 "$SETTINGS/chain-multiplex-$N.conf"
    fi
    if [ ! -f "$SETTINGS/chain-$N.conf" ]; then
        cat > "$SETTINGS/chain-$N.conf" <<EOF
# SYNWAVE DAB chain of multiplex $N (docs/RUNNING.md). Nothing is transmitted.
multiplex_file = chain-multiplex-$N.conf
data_dir = /var/lib/synwave-chain-$N
statistics_file = /run/synwave-chain-$N/statistics.json
encoder_port_base = $((9500 + STEP * 100))
source.1 = silence
source.5 = none
mux.eti_tcp_listen = 127.0.0.1:$((9411 + STEP * 2))
mux.edi_tcp_listen = 127.0.0.1:$((9410 + STEP * 2))
EOF
        chmod 644 "$SETTINGS/chain-$N.conf"
    fi
    python3 -B "$TARGET/synwave_chain.py" --config "$SETTINGS/chain-$N.conf" --check || fail "the settings in $SETTINGS/chain-$N.conf are refused"
    N=$((N + 1))
done

if [ "$SERVICE" = yes ]; then
    install -m 644 "$SOURCE/docs/examples/synwave-chain.service" /etc/systemd/system/synwave-chain.service
    install -m 644 "$SOURCE/docs/examples/synwave-chain@.service" "/etc/systemd/system/synwave-chain@.service"
    systemctl daemon-reload
    systemctl try-restart synwave-chain.service 'synwave-chain@*.service' || true
    echo "install_chain: done. The service is off unless you had enabled it: systemctl enable --now synwave-chain"
else
    echo "install_chain: programs in $TARGET and $ENCODER, settings in $SETTINGS (no service)"
fi
