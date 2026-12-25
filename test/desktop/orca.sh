#!/bin/sh
# Drive a real screen reader on an isolated X server and accessibility bus.
# Never reuse the caller's display, personal Orca settings or audio device.
set -eu
root=$(CDPATH='' cd "$(dirname "$0")/../.." && pwd)
. "$root/test/timeout.sh"

if [ "${1:-}" != --private ]; then
    tmp=$(mktemp -d "${TMPDIR:-/tmp}/gyr-orca.XXXXXX")
    trap 'rm -rf "$tmp"' EXIT
    if [ "${1:-}" = --probe ]; then
        cp "${2:?supply a prebuilt widgets program}" "$tmp/widgets"
    else
        gyr=${1:?usage: orca.sh GYR or orca.sh --probe PROGRAM}
        bounded 180 "$gyr" build --host native --wake epoll "$root/examples/widgets" -o "$tmp/widgets" || exit $?
    fi
    mkdir -m 700 "$tmp/home" "$tmp/runtime"
    export HOME="$tmp/home" XDG_RUNTIME_DIR="$tmp/runtime" XDG_CONFIG_HOME="$tmp/home/.config"
    export XDG_CACHE_HOME="$tmp/home/.cache" XDG_DATA_HOME="$tmp/home/.local/share"
    export GSETTINGS_BACKEND=memory XDG_SESSION_TYPE=x11 LANG=C.UTF-8 LC_ALL=C.UTF-8
    unset WAYLAND_DISPLAY SESSION_MANAGER AT_SPI_BUS_ADDRESS DBUS_SESSION_BUS_ADDRESS
    bounded 105 xvfb-run -a -f "$tmp/xauthority" -s '-screen 0 1280x900x24' \
        dbus-run-session -- sh "$root/test/desktop/orca.sh" --private "$tmp" || exit $?
    exit 0
fi
[ "${XAUTHORITY:-}" = "$2/xauthority" ] && [ "$HOME" = "$2/home" ] || exit 1
cd "$2"
export AT_SPI_BUS_ADDRESS="$DBUS_SESSION_BUS_ADDRESS" SDL_VIDEO_DRIVER=x11 SDL_AUDIO_DRIVER=dummy
export NO_AT_BRIDGE=1
registry=
for path in /usr/libexec/at-spi2-registryd /usr/lib*/at-spi2-core/at-spi2-registryd /usr/lib/*/at-spi2-core/at-spi2-registryd; do
    if [ -x "$path" ]; then registry=$path; break; fi
done
[ -n "$registry" ] || { echo "missing AT-SPI registry" >&2; exit 1; }
reader='' app='' server='' reg=''
cleanup() {
    for pid in $reader $app $reg $server; do
        kill "$pid" 2>/dev/null || :
        reap "$pid" 4 || :
    done
}
trap cleanup EXIT
mkdir speech speech-log
cat >speech/speechd.conf <<'CONF'
AudioOutputMethod "alsa"
AudioALSADevice "null"
AddModule "espeak-ng" "sd_espeak-ng" "espeak-ng.conf"
DefaultModule espeak-ng
CONF
cp -R "${SPEECHD_CONFIG_DIR:-/etc/speech-dispatcher}/modules" speech/
export SPEECHD_ADDRESS="unix_socket:$PWD/runtime/speech.sock"
speech-dispatcher -s -S "$PWD/runtime/speech.sock" -C "$PWD/speech" -L "$PWD/speech-log" >dispatcher.log 2>&1 &
server=$!
"$registry" >registry.log 2>&1 &
reg=$!
i=0
while [ ! -S "$PWD/runtime/speech.sock" ] || ! gdbus call --session --dest org.freedesktop.DBus \
    --object-path /org/freedesktop/DBus --method org.freedesktop.DBus.NameHasOwner org.a11y.atspi.Registry | grep -q true; do
    i=$((i + 1))
    [ "$i" -lt 100 ] || { cat dispatcher.log registry.log >&2; exit 1; }
    sleep 0.1
done
orca --debug-file "$PWD/speech.log" >orca.log 2>&1 &
reader=$!

# Require actual utterances after each key, not the event trace. Orca
# versions vary in capitalisation and can split a label and its role.
spoken() {
    i=0
    while [ "$i" -lt 80 ]; do
        if [ -s speech.log ] && tail -n "+$line" speech.log | grep -i 'speech output:' | grep -Eiq "$1"; then
            return 0
        fi
        kill -0 "$reader" "$server" || break
        i=$((i + 1))
        sleep 0.1
    done
    echo "Missing Orca announcement matching $1" >&2
    cat orca.log dispatcher.log >&2
    grep -i 'speech output:' speech.log >&2 || :
    exit 1
}
press() {
    line=$(( $(wc -l <speech.log) + 1 ))
    xdotool key "$1"
    spoken "$2"
}
line=1
spoken 'screen reader on|orca.*start'
./widgets >widgets.log 2>&1 &
app=$!
window=$(bounded 12 xdotool search --onlyvisible --sync --pid "$app" --name 'gui widgets' || exit $?)
xdotool windowfocus "$window"
spoken 'gui widgets'
press Tab 'your name'
xdotool type --delay 160 Orb
press Tab 'dark'
press space "['\"](not )?checked"
press space "['\"](not )?checked"
press Tab 'volume'
press Right '42'
press Tab 'add a line'
press shift+Tab 'volume'
press shift+Tab 'dark'
press shift+Tab 'your name'
spoken 'Orb'
grep -i 'speech output:' speech.log | grep -Eiq "['\"]checked" || exit 1
grep -i 'speech output:' speech.log | grep -Eiq "['\"]not checked" || exit 1
echo "ok    Orca announced text, checkbox state changes, slider adjustment and button focus"
