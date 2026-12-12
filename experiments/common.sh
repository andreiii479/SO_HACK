# Shared by the scripts in this directory, which source it.
# Each run starts a program paused, so every condition starts in the same way:
#   start_paused <cpu> <program> [args]   sets $target
#   observe <output>                      attaches the observer to $target
#   resume_and_wait                       sets $run_ms

set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
bin=$root/bazel-bin
cd "$root"
bazel build //... >/dev/null 2>&1 || {
	echo "Build failed; run 'bazel build //...' to see why." >&2
	exit 1
}

# Two different physical cores on our laptop. The same ones in every run.
target_cpu=${TARGET_CPU:-1}
other_cpu=${OTHER_CPU:-2}

saved=$root/results/experiments
mkdir -p "$saved"
tmp=$(mktemp -d)
target=
pids=()
cleanup() {
	[ ${#pids[@]} -eq 0 ] || kill -KILL "${pids[@]}" 2>/dev/null || true
	stop_tool
	rm -rf "$tmp"
}
trap cleanup EXIT

sudo=
need_root() {
	[ "$(id -u)" -eq 0 ] && return
	sudo=sudo
	sudo -v
}

wait_for_text() {
	local i

	for ((i = 0; i < 100; i++)); do
		grep -q "$1" "$2" && return
		sleep 0.1
	done
	echo "Did not start: $(cat "$2")" >&2
	exit 1
}

start_paused() {
	local cpu=$1

	shift
	taskset -c "$cpu" sh -c 'kill -STOP $$; exec "$@"' sh "$@" \
		>"$tmp/stdout" &
	target=$!
	pids+=("$target")
	while [[ $(ps -o stat= -p "$target") != T* ]]; do
		sleep 0.05
	done
}

tool=
observe() {
	$sudo "$bin/observer/observer" "${2:-$target}" >"$1" 2>"$tmp/log" &
	tool=$!
	wait_for_text "Watching PID" "$tmp/log"
}

# The observer does not stop by itself when the program ends.
stop_tool() {
	[ -n "$tool" ] || return 0
	$sudo kill -INT "$tool" 2>/dev/null || true
	wait "$tool" 2>/dev/null || true
	tool=
}

# An idle core starts slowly: on our laptop it needs about 2 seconds of load to go
# from 2 to 5 GHz. Without this, a run that starts after a pause seems slower.
warm_up() {
	local other

	taskset -c "$other_cpu" timeout 3 sh -c 'while :; do :; done' &
	other=$!
	# timeout always reports a failure.
	taskset -c "$target_cpu" timeout 3 sh -c 'while :; do :; done' || true
	wait "$other" || true
}

resume_and_wait() {
	local start end

	warm_up
	start=$EPOCHREALTIME
	kill -CONT "$target"
	wait "$target"
	end=$EPOCHREALTIME
	run_ms=$(awk -v a="$start" -v b="$end" 'BEGIN { printf "%.1f", (b - a) * 1000 }')
}

# Describe the machine, as a comment in the saved files.
machine() {
	echo "# $(. /etc/os-release && echo "$PRETTY_NAME"), Linux $(uname -r), $(nproc) CPUs, $(date +%F), programs on CPUs $target_cpu and $other_cpu"
}

# Print a Markdown table with "median (min-max)" for each condition.
# Usage: summary <file> <header>
summary() {
	echo "$2"
	echo "$2" | sed 's/[^|]//g; s/|/| --- /g; s/ --- $//'
	awk -f "$root/experiments/summary.awk" "$1"
}
