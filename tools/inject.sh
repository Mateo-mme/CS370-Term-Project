#!/usr/bin/env bash
# Fault injection for the supervision tests (slice 3): kills one sensor
# process of a running crop_guard --arch=multi with SIGKILL, so the system log
# shows detection -> degraded mode -> restart -> restored.
#
#   tools/inject.sh pir|hcsr04 [PID_FILE]     (default data/crop_guard.pids)
#
# The pid comes from crop_guard's pid file; it is only killed if
# /proc/<pid>/cmdline shows a crop_sensor process for that sensor, so a stale
# file cannot hit an unrelated process.
set -euo pipefail

name=${1:-}
pidfile=${2:-data/crop_guard.pids}
case "$name" in
pir | hcsr04) ;;
*)
    echo "usage: $0 pir|hcsr04 [PID_FILE]" >&2
    exit 2
    ;;
esac
if [[ ! -r "$pidfile" ]]; then
    echo "$0: no pid file $pidfile (is crop_guard --arch=multi running?)" >&2
    exit 1
fi

pid=""
while read -r key value; do
    if [[ "$key" == "$name" ]]; then
        pid=$value
    fi
done <"$pidfile"
if [[ ! "$pid" =~ ^[1-9][0-9]*$ ]]; then
    echo "$0: $name is not running now (pid file says '${pid:-nothing}')" >&2
    exit 1
fi

cmdline=$(tr '\0' ' ' <"/proc/$pid/cmdline" 2>/dev/null || true)
if [[ "$cmdline" != *crop_sensor*"--sensor=$name"* ]]; then
    echo "$0: pid $pid is not the $name sensor process ('$cmdline'); not killing" >&2
    exit 1
fi

kill -KILL "$pid"
echo "injected: SIGKILL to $name pid=$pid at $(date -u +%Y-%m-%dT%H:%M:%S.%3NZ)"
