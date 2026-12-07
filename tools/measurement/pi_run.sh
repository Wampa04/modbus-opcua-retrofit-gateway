#!/bin/bash
# Pi-Seite eines Messdurchlaufs. Wird von run.py per SSH aufgerufen (Skript über stdin).
#
#   pi_run.sh start <config_path> <run_dir> [host:port ...]
#                                             Drosselung und Slaves prüfen, Mitschnitt, Gateway, Ressourcen-Log
#   pi_run.sh stop <run_dir>                  alles beenden, Drosselung und verworfene Pakete melden
#
# Ausgabe: key=value-Zeilen auf stdout. Exit 2: Pi drosselt; Exit 3: Aufruf oder Zustand falsch
# (auch: Gateway oder tcpdump eines abgebrochenen Laufs läuft noch); Exit 4: Slave vom Pi aus nicht erreichbar.
# Einmalig auf dem Pi: Release-Build nach gateway/build-release, tcpdump ohne root
# (sudo setcap cap_net_raw,cap_net_admin=eip /usr/bin/tcpdump).
set -euo pipefail

GATEWAY=${GATEWAY:-/home/oberndt/ba-retrofit-gateway/gateway/build-release/gateway}
FILTER='tcp port 502 or tcp portrange 5020-5038 or tcp port 4840'

value() { "$@" | cut -d= -f2; }

# Wartet bis zu 5 s auf das Ende des Prozesses, danach SIGKILL
stop_pid() {
    local pid=$1 signal=$2
    kill "-$signal" "$pid" 2>/dev/null || return 0
    for _ in $(seq 50); do
        kill -0 "$pid" 2>/dev/null || return 0
        sleep 0.1
    done
    kill -KILL "$pid" 2>/dev/null || true
}

start() {
    local config=$1 dir=$2 throttled target unreachable=()
    shift 2
    throttled=$(value vcgencmd get_throttled)
    echo "throttled_before=$throttled"
    [ "$throttled" = "0x0" ] || exit 2
    # Ein übrig gebliebenes Gateway würde Port 4840 belegen und statt des neuen gemessen
    if pgrep -f "$GATEWAY" >/dev/null || pgrep -x tcpdump >/dev/null; then
        echo "gateway or tcpdump of an earlier run still running, run stop on its run dir first" >&2
        exit 3
    fi
    # Erreichbarkeit vom Pi aus, denn die Firewall des Desktop-Rechners prüft nur fremde Verbindungen
    for target in "$@"; do
        timeout 1 bash -c "</dev/tcp/${target%:*}/${target##*:}" 2>/dev/null || unreachable+=("$target")
    done
    [ ${#unreachable[@]} -eq 0 ] || { echo "slaves unreachable from the Pi: ${unreachable[*]}" >&2; exit 4; }
    [ -x "$GATEWAY" ] || { echo "gateway binary missing: $GATEWAY" >&2; exit 3; }
    [ -f "$config" ] || { echo "config missing: $config" >&2; exit 3; }
    [ ! -e "$dir" ] || { echo "run dir already exists: $dir" >&2; exit 3; }
    mkdir -p "$dir"
    echo "temp_before=$(value vcgencmd measure_temp)"
    echo "gateway_sha256=$(sha256sum "$GATEWAY" | cut -d' ' -f1)"
    echo "clk_tck=$(getconf CLK_TCK)"

    # Alle Hintergrundprozesse ohne stdin und mit eigener Ausgabe, damit die SSH-Sitzung endet
    setsid tcpdump -i eth0 -B 16384 -s 0 -w "$dir/capture.pcap" "$FILTER" \
        </dev/null >"$dir/tcpdump.log" 2>&1 &
    echo $! >"$dir/tcpdump.pid"
    # tcpdump muss laufen, bevor das Gateway die ersten Verbindungen aufbaut
    sleep 1
    setsid "$GATEWAY" "$config" </dev/null >"$dir/gateway.log" 2>&1 &
    local gateway=$!
    echo "$gateway" >"$dir/gateway.pid"
    # Je Sekunde CPU-Zeit (Felder 14 und 15 von /proc/<pid>/stat) und RSS des Gateways
    setsid bash -c '
        echo t_unix,utime_ticks,stime_ticks,rss_kb
        while [ -r /proc/$0/stat ]; do
            read -r -a stat </proc/$0/stat || break
            rss=$(awk "/^VmRSS:/ {print \$2}" /proc/$0/status 2>/dev/null) || break
            echo "$(date +%s.%N),${stat[13]},${stat[14]},$rss"
            sleep 1
        done' "$gateway" </dev/null >"$dir/resources.csv" 2>/dev/null &
    echo $! >"$dir/monitor.pid"
}

stop() {
    local dir=$1 dropped
    # SIGTERM statt SIGINT: Hintergrundprozesse einer nicht interaktiven bash ignorieren SIGINT;
    # Gateway und tcpdump beenden sich bei SIGTERM ebenso geordnet
    [ -d "$dir" ] || { echo "run dir missing: $dir" >&2; exit 3; }
    stop_pid "$(cat "$dir/gateway.pid")" TERM
    stop_pid "$(cat "$dir/monitor.pid")" TERM
    stop_pid "$(cat "$dir/tcpdump.pid")" TERM
    dropped=$(grep -o '[0-9]* packets dropped by kernel' "$dir/tcpdump.log" | cut -d' ' -f1 || true)
    echo "throttled_after=$(value vcgencmd get_throttled)"
    echo "temp_after=$(value vcgencmd measure_temp)"
    echo "dropped=${dropped:-unknown}"
}

case "${1:-}" in
    start) [ $# -ge 3 ] || exit 3; start "${@:2}" ;;
    stop) [ $# -eq 2 ] || exit 3; stop "$2" ;;
    *) echo "usage: pi_run.sh start <config> <run_dir> [host:port ...] | stop <run_dir>" >&2; exit 3 ;;
esac
