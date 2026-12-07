#!/usr/bin/env bash
# Soak runs of the complete system (slice 4; see docs/soak.md).
#
#   tools/soak.sh preflight                     checks before a run (PASS/WARN/FAIL)
#   tools/soak.sh start NAME [crop_guard args]  start as systemd user unit crop-soak-NAME
#   tools/soak.sh status NAME                   unit state, last heartbeat, row counts
#   tools/soak.sh inject NAME pir|hcsr04        kill one sensor process (tools/inject.sh)
#   tools/soak.sh stop NAME                     SIGTERM -> orderly shutdown line
#   tools/soak.sh check NAME [checker args]     crop_soakcheck on the run directory
#   tools/soak.sh evidence NAME [checker args]  data/soak/NAME/evidence.txt: the log
#                                               lines a grader needs + check output
#
# Each run writes to data/soak/NAME/ (system.log, events.csv,
# investigations.csv, resources.csv, crop_guard.pids, command.txt). Videos go
# to data/video/ as usual; frames are deleted after classification.
# NAME: letters, digits, '_' and '-' only. Arguments after NAME are passed to
# crop_guard as separate words (never through a shell); later options
# override the defaults, e.g. --heartbeat-s=120 or --duration-s=172800.
set -euo pipefail

REPO=$(cd "$(dirname "$0")/.." && pwd)
cd "$REPO"
GUARD=build/crop_guard
CHECK=build/crop_soakcheck

die() {
    echo "soak.sh: $*" >&2
    exit 1
}

need_name() {
    [[ ${1:-} =~ ^[A-Za-z0-9_-]+$ ]] || die "NAME must match [A-Za-z0-9_-]+ (got '${1:-}')"
}

unit() { echo "crop-soak-$1"; }
rundir() { echo "data/soak/$1"; }

cmd_preflight() {
    local fails=0
    pass() { printf 'PASS  %-12s %s\n' "$1" "$2"; }
    warn() { printf 'WARN  %-12s %s\n' "$1" "$2"; }
    fail() {
        printf 'FAIL  %-12s %s\n' "$1" "$2"
        fails=$((fails + 1))
    }

    if make -q all >/dev/null 2>&1; then
        pass build "binaries are up to date"
    else
        fail build "binaries missing or older than the sources: run make"
    fi

    local active
    active=$(systemctl --user list-units 'crop-soak-*' --state=active --no-legend 2>/dev/null | awk '{print $1}' | tr '\n' ' ')
    if pgrep -x crop_guard >/dev/null || [[ -n $active ]]; then
        fail running "crop_guard already running ${active}(the GPIO lines would be busy)"
    else
        pass running "no crop_guard running"
        if out=$("$GUARD" --probe 2>&1); then
            pass gpio "$(echo "$out" | tr '\n' ' ')"
        else
            fail gpio "crop_guard --probe failed: $(echo "$out" | tr '\n' ' ')"
        fi
        if out=$(build/crop_cam --check 2>&1); then
            pass camera "$(echo "$out" | tail -1)"
        else
            fail camera "crop_cam --check failed: $(echo "$out" | tail -1)"
        fi
    fi

    # Worst case for 48 h: an investigation every (30 s cooldown + ~10 s run)
    # with a ~1.5 MB video each (frames deleted), plus continuous ranging rows
    # (10/s, ~70 B) and logs.
    local free_mb worst_mb
    mkdir -p data
    free_mb=$(df -Pm data | awk 'NR==2 {print $4}')
    worst_mb=$(((172800 / 40) * 3 / 2 + 172800 * 10 * 70 / 1048576 + 100))
    if ((free_mb > worst_mb + 1024)); then
        pass disk "${free_mb} MiB free; 48 h worst case ~${worst_mb} MiB + 1024 MiB floor"
    elif ((free_mb > 2048)); then
        warn disk "${free_mb} MiB free; 48 h worst case ~${worst_mb} MiB: may hit the floor (investigations pause)"
    else
        fail disk "${free_mb} MiB free"
    fi

    if [[ $(timedatectl show -p NTPSynchronized --value 2>/dev/null) == yes ]]; then
        pass clock "NTP synchronized"
    else
        warn clock "NTP not synchronized: wall times in the logs may jump"
    fi
    if [[ $(loginctl show-user "$USER" -p Linger --value 2>/dev/null) == yes ]]; then
        pass linger "user units keep running after logout"
    else
        fail linger "linger is off: run 'sudo loginctl enable-linger $USER'"
    fi
    local wifi
    wifi=$(rfkill list wifi 2>/dev/null | awk -F': ' '/Soft blocked/ {print $2; exit}')
    warn wifi "Wi-Fi soft blocked: ${wifi:-unknown} (record it: earlier PIR false triggers correlated with Wi-Fi)"

    echo "preflight: $([[ $fails -eq 0 ]] && echo PASS || echo "FAIL ($fails)")"
    return $((fails > 0))
}

cmd_start() {
    need_name "${1:-}"
    local name=$1 dir u
    shift
    dir=$(rundir "$name")
    u=$(unit "$name")
    [[ -e $dir/system.log ]] && die "$dir already has a run; pick a new NAME (existing data is never overwritten)"
    systemctl --user is-active --quiet "$u" && die "$u is already running"
    mkdir -p "$dir" data/video
    local args=("$REPO/$GUARD" --investigate --min-cm=15 --alert-cm=24 --quiet --frames=delete
        --resource-s=60 --out="$dir/events.csv" --inv-out="$dir/investigations.csv"
        --log="$dir/system.log" --resources="$dir/resources.csv" --pid-file="$dir/crop_guard.pids"
        "$@")
    printf '%q ' "${args[@]}" >"$dir/command.txt"
    echo >>"$dir/command.txt"
    # KillMode=mixed: SIGTERM goes to crop_guard only; it stops its sensor
    # processes and the worker itself (they would otherwise get SIGTERM too and
    # be logged as process exits). Restart only after a crash or a signal.
    systemd-run --user --unit="$u" --description="crop_guard soak $name" \
        -p WorkingDirectory="$REPO" -p Restart=on-abnormal -p RestartSec=5 \
        -p KillMode=mixed -p KillSignal=SIGTERM -p TimeoutStopSec=60 \
        "${args[@]}"
    echo "started $u; files in $dir; stop with: tools/soak.sh stop $name"
}

cmd_stop() {
    need_name "${1:-}"
    local u
    u=$(unit "$1")
    systemctl --user stop "$u" || true
    echo "stopped $u; last log line:"
    tail -n 1 "$(rundir "$1")/system.log" 2>/dev/null || echo "(no log)"
}

cmd_status() {
    need_name "${1:-}"
    local dir
    dir=$(rundir "$1")
    systemctl --user status "$(unit "$1")" --no-pager -n 0 2>/dev/null | head -5 || true
    echo "last heartbeat:"
    grep 'event=heartbeat' "$dir/system.log" 2>/dev/null | tail -n 1 | cut -c1-240 || true
    echo "warnings/errors so far: $(grep -c 'level=\(warn\|error\)' "$dir/system.log" 2>/dev/null || echo 0)"
    for f in events.csv investigations.csv resources.csv; do
        [[ -f $dir/$f ]] && echo "$f: $(($(wc -l <"$dir/$f") - 1)) rows"
    done
    df -Pm data | awk 'NR==2 {print "disk free: " $4 " MiB"}'
}

cmd_inject() {
    need_name "${1:-}"
    tools/inject.sh "${2:-}" "$(rundir "$1")/crop_guard.pids"
}

cmd_check() {
    need_name "${1:-}"
    local dir
    dir=$(rundir "$1")
    shift
    "$CHECK" --dir="$dir" "$@"
}

# Verbatim lines of system.log, in order: the startup line, the first and
# last heartbeat and every EVERY-th one (default 12: every 6 h at 30 min),
# every heartbeat with a fault or a process not up, every warn/error line,
# every process/degraded/restored/sensor/storage line, and the shutdown line.
# Then the checker's output. Nothing in the run directory is changed except
# evidence.txt (rewritten each time).
cmd_evidence() {
    need_name "${1:-}"
    local name=$1 dir log out
    dir=$(rundir "$name")
    log=$dir/system.log
    out=$dir/evidence.txt
    shift
    [[ -f $log ]] || die "no $log"
    local state
    state=$(systemctl --user is-active "$(unit "$name")" 2>/dev/null || true)
    {
        echo "# Evidence extract of $log ($(wc -l <"$log") lines; the full file is the record)"
        echo "# generated $(date -u +%Y-%m-%dT%H:%M:%SZ) by tools/soak.sh evidence; unit state: ${state:-unknown}"
        [[ -f $dir/command.txt ]] && sed 's/^/# /' "$dir/command.txt"
        echo
        awk -v every="${EVERY:-12}" '
            FNR == NR { if ($0 ~ / event=heartbeat /) last = FNR; next }
            / event=heartbeat / {
                n++
                if (n == 1 || FNR == last || n % every == 0 ||
                    $0 !~ / faults=none / || $0 ~ /=(down|starting) / || $0 ~ / mode=/ && $0 !~ / mode=both /)
                    print
                next
            }
            / level=(warn|error) / ||
            / event=(startup|shutdown|process_[a-z_]+|degraded|restored|sensor_[a-z_]+|storage_[a-z_]+) / { print }
        ' "$log" "$log"
        echo
        echo "# tools/soak.sh check $name $*"
        "$CHECK" --dir="$dir" "$@" || true
    } >"$out"
    echo "wrote $out ($(wc -l <"$out") lines)"
}

case "${1:-}" in
preflight) cmd_preflight ;;
start) shift && cmd_start "$@" ;;
stop) shift && cmd_stop "$@" ;;
status) shift && cmd_status "$@" ;;
inject) shift && cmd_inject "$@" ;;
check) shift && cmd_check "$@" ;;
evidence) shift && cmd_evidence "$@" ;;
*)
    sed -n '2,17p' "$0" >&2
    exit 2
    ;;
esac
