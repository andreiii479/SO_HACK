#!/bin/bash
# Make one capture. ./run.sh makes all of them.
#
# Usage: ./run-one.sh <workload> <ipc> [role]
#   workload: market-data | cpu-intensive | io-intensive
#   ipc:      shm | unix | net
#   role:     consumer (default) | producer
# Output:     results/<workload>-<ipc>-<role>.json (one JSON object per line)
#             results/io-intensive-<ipc>-latency.txt (the latency of each update,
#             in ns, only for the io-intensive consumers)
#             An existing file is replaced only if the run succeeds.
#
# The observed program is paused until the observer is attached, so even very
# short runs (market-data) are captured. The counts therefore also include the
# startup of the program (exec, loading libraries).

set -euo pipefail

usage() {
	echo "Usage: $0 <market-data|cpu-intensive|io-intensive> <shm|unix|net> [consumer|producer]" >&2
	exit 1
}

[ $# -ge 2 ] || usage
workload=$1
ipc=$2
role=${3:-consumer}

case $workload in
market-data) prefix=md ;;
cpu-intensive) prefix=cpuint ;;
io-intensive) prefix=io ;;
*) usage ;;
esac

case $ipc in
shm) dir=shm ;;
unix) dir=unix-sock ;;
net) dir=net-sock ;;
*) usage ;;
esac

case $role in
consumer | producer) ;;
*) usage ;;
esac

sudo=sudo
[ "$(id -u)" -eq 0 ] && sudo=

root=$(cd "$(dirname "$0")" && pwd)
cd "$root"
bazel build //... >/dev/null 2>&1 || {
	echo "Build failed; run 'bazel build //...' to see why." >&2
	exit 1
}

# Ask for the password now: the observer runs in the background.
[ -z "$sudo" ] || sudo -v

bin=$root/bazel-bin
producer_bin=$bin/$workload/$prefix-$ipc-producer
consumer_bin=$bin/$workload/$prefix-$ipc-consumer
out=$root/results/$workload-$ipc-$role.json
stats=$out.tmp
log=$(mktemp)
mkdir -p "$root/results"

pids=()
cleanup() {
	kill "${pids[@]}" 2>/dev/null || true
	# A paused process only handles the signal once it is resumed.
	kill -CONT "${pids[@]}" 2>/dev/null || true
	wait 2>/dev/null || true
	rm -f "$log" "$stats"
}
trap cleanup EXIT

fail() {
	echo "$1" >&2
	echo "Run failed, not saved: $out" >&2
	exit 1
}

is_running() {
	kill -0 "$1" 2>/dev/null
}

is_paused() {
	[[ $(ps -o stat= -p "$1") == T* ]]
}

# Wait up to 10 seconds for a command to succeed.
wait_until() {
	local i

	for ((i = 0; i < 100; i++)); do
		"$@" && return 0
		sleep 0.1
	done
	return 1
}

# Wait for a program to end and stop the script if it failed. Polling first,
# because wait alone may also return when the program was paused.
wait_success() {
	local pid=$1 name=$2 status=0

	while is_running "$pid"; do
		sleep 0.05
	done
	wait "$pid" || status=$?
	[ "$status" -eq 0 ] || fail "$name failed with exit status $status"
}

# Workloads open their input files relative to the variant directory.
cd "$root/$workload/$dir"

if [ "$role" = consumer ]; then
	target_bin=$consumer_bin
	other_bin=$producer_bin
	"$producer_bin" >/dev/null &
	other=$!
	pids+=("$other")
	sleep 0.5
else
	target_bin=$producer_bin
	other_bin=$consumer_bin
fi

# The shell pauses itself, then exec turns it into the program: same PID.
sh -c 'kill -STOP $$; exec "$0"' "$target_bin" >/dev/null &
target=$!
pids+=("$target")
wait_until is_paused "$target" || fail "Could not pause $target_bin"

$sudo "$bin/observer/observer" "$target" >"$stats" 2>"$log" &
observer=$!
pids+=("$observer")
wait_until grep -q "Watching PID" "$log" ||
	fail "The observer did not start: $(cat "$log")"

kill -CONT "$target"

if [ "$role" = producer ]; then
	sleep 0.5
	"$consumer_bin" >/dev/null &
	other=$!
	pids+=("$other")
fi

# Check first the program that ends first: if it failed, the other one may wait
# for it forever.
while is_running "$target" && is_running "$other"; do
	sleep 0.05
done
if is_running "$target"; then
	wait_success "$other" "$(basename "$other_bin")"
	wait_success "$target" "$(basename "$target_bin")"
else
	wait_success "$target" "$(basename "$target_bin")"
	wait_success "$other" "$(basename "$other_bin")"
fi
# Let the observer emit the last interval.
sleep 1.5

# Not is_running: signalling a process owned by root may not be allowed.
ps -p "$observer" >/dev/null ||
	fail "The observer stopped too early: $(cat "$log")"
grep -q '"syscall_count":[1-9]' "$stats" ||
	fail "The observer captured no syscalls"

if [ "$workload-$role" = io-intensive-consumer ]; then
	# The next run overwrites updates.log, so keep the part that we need.
	sed -E 's/.*latency: ([0-9]+) ns.*/\1/' updates.log \
		>"$root/results/$workload-$ipc-latency.txt"
fi
mv "$stats" "$out"
echo "Observer output: $out ($(wc -l <"$out") samples)"
