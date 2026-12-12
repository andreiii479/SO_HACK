#!/bin/bash
# Usage: ./tests/known-answer.sh [THREADS]
# Checks that each state is the right one, not only that the states add up. The
# test program computes, sleeps, then competes for its core, 3 seconds each, and
# measures itself with other clocks. The observer must find the same times.
# Without an argument, it runs with 1 and with 2 threads.

set -euo pipefail

# How far the observer can be from the program, for each state. In our runs the
# difference was about 0.1%; the rest is room for a busy machine.
tolerance_percent=1
# The states must add up to the lifetime of the threads, in every sample.
tolerance_sum_ms=0.1

[ $# -gt 0 ] || { "$0" 1 && exec "$0" 2; exit; }
threads=$1

sudo=sudo
[ "$(id -u)" -eq 0 ] && sudo=

cd "$(dirname "$0")/.."
bazel build //observer //tests:known-answer >/dev/null 2>&1 || {
	echo "Build failed; run 'bazel build //...' to see why." >&2
	exit 1
}
[ -z "$sudo" ] || sudo -v

dir=$(mktemp -d)
target=
cleanup() {
	[ -z "$target" ] || kill -KILL "$target" 2>/dev/null || true
	rm -rf "$dir"
}
trap cleanup EXIT

# The shell pauses itself, then exec turns it into the program: same PID.
sh -c 'kill -STOP $$; exec "$0" "$1"' ./bazel-bin/tests/known-answer "$threads" \
	>"$dir/program" &
target=$!
# The program needs 9 seconds; the rest is for the last sample.
$sudo timeout -s INT 12 ./bazel-bin/observer/observer "$target" \
	>"$dir/out" 2>"$dir/log" &
for _ in $(seq 100); do
	grep -q "Watching PID" "$dir/log" && break
	sleep 0.1
done
grep -q "Watching PID" "$dir/log" || {
	echo "FAIL: the observer did not start:" >&2
	cat "$dir/log" >&2
	exit 1
}
kill -CONT "$target"
wait "$target"
target=
wait || true # timeout always reports a failure

echo "== $threads thread(s), one line per second"
jq -r '[.on_cpu_ms, .runnable_delay_ms, .blocked_ms, .syscall_count,
	((.current_call.age_ms // {} | keys[0]) // "-")] | @tsv' "$dir/out" |
	awk -F '\t' '
		BEGIN { printf "%8s %12s %9s %6s  %s\n", "on-CPU",
			"CPU wait", "blocked", "calls", "in call" }
		{ printf "%8.1f %12.1f %9.1f %6d  %s\n", $1, $2, $3, $4, $5 }'

jq -rs --slurpfile program "$dir/program" --argjson threads "$threads" \
	--argjson percent "$tolerance_percent" \
	--argjson sum_ms "$tolerance_sum_ms" '
	def total(f): map(f) | add;
	def round3: . * 1000 | round / 1000;
	def check(name; seen; expected):
		((seen - expected) / expected * 100) as $diff |
		{ok: (($diff | fabs) <= $percent),
		 text: "\(name): observer \(seen | round3) ms, program \(expected) ms, difference \($diff | round3)%"};

	. as $samples | $program[0] as $p |
	# The sum of the states, compared with the lifetime of the threads.
	($samples | map(.on_cpu_ms + .runnable_delay_ms + .blocked_ms -
			.alive_ms | fabs) | max) as $sum_diff |
	# The sleep must be visible before it ends, in every sample.
	($samples | map(select((.current_call.age_ms.clock_nanosleep // 0) > 1000))
	 | length) as $open |
	[
		check("on-CPU"; $samples | total(.on_cpu_ms); $p.on_cpu_ms),
		check("waiting for a CPU"; $samples | total(.runnable_delay_ms);
		      $p.waiting_ms),
		check("blocked in clock_nanosleep";
		      $samples | total(.blocked_in_ms.clock_nanosleep // 0);
		      $p.blocked_ms),
		{ok: ($sum_diff <= $sum_ms),
		 text: "sum of the states: at most \($sum_diff | round3) ms from the lifetime of the threads"},
		{ok: ($open >= 1),
		 text: "samples that show the sleep before it ends: \($open)"}
	] | (.[] | "\(if .ok then "ok  " else "BAD " end) \(.text)"),
	(if all(.ok) then "PASS" else "FAIL" end)' "$dir/out" | tee "$dir/verdict"

grep -qx PASS "$dir/verdict"
