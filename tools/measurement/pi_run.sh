#!/bin/bash
# Pi side of a measurement run. Called by run.py via SSH (script over stdin).
#
#   pi_run.sh start <config_path> <run_dir> [host:port ...]
#                                             check throttling and slaves, capture, gateway, resource log
#   pi_run.sh stop <run_dir>                  stop everything, report throttling and dropped packets
#
# Output: key=value lines on stdout. Exit 2: Pi is throttling; exit 3: wrong usage or state
# (also: gateway or tcpdump of an aborted run still running); exit 4: slave not reachable from the Pi.
# Once on the Pi: release build into gateway/build-release, tcpdump without root
# (sudo setcap cap_net_raw,cap_net_admin=eip /usr/bin/tcpdump).
set -euo pipefail

GATEWAY=${GATEWAY:-/home/oberndt/ba-retrofit-gateway/gateway/build-release/gateway}
FILTER='tcp port 502 or tcp portrange 5020-5038 or tcp port 4840'

value() { "$@" | cut -d= -f2; }

# Waits up to 5 s for the process to end, then SIGKILL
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
    # A leftover gateway would occupy port 4840 and be measured instead of the new one
    if pgrep -f "$GATEWAY" >/dev/null || pgrep -x tcpdump >/dev/null; then
        echo "gateway or tcpdump of an earlier run still running, run stop on its run dir first" >&2
        exit 3
    fi
    # Reachability from the Pi, because the desktop computer's firewall only filters outside connections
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

    # All background processes without stdin and with their own output so that the SSH session ends
    setsid tcpdump -i eth0 -B 16384 -s 0 -w "$dir/capture.pcap" "$FILTER" \
        </dev/null >"$dir/tcpdump.log" 2>&1 &
    echo $! >"$dir/tcpdump.pid"
    # tcpdump must be running before the gateway opens its first connections
    sleep 1
    setsid "$GATEWAY" "$config" </dev/null >"$dir/gateway.log" 2>&1 &
    local gateway=$!
    echo "$gateway" >"$dir/gateway.pid"
    # Every second the gateway's CPU time (fields 14 and 15 of /proc/<pid>/stat) and RSS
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
    # SIGTERM instead of SIGINT: background processes of a non-interactive bash ignore SIGINT;
    # gateway and tcpdump shut down just as cleanly on SIGTERM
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
