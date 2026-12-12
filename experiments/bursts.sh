#!/bin/bash
# Usage: ./experiments/bursts.sh [RUNS] [RATE] [BURST]
# The io-intensive producers send everything at once, so the latency measures the
# queue. Here the same programs send the same 10000 updates at RATE per second on
# average: evenly spaced, or BURST updates at a time. Does not need root.
# Output: results/experiments/bursts.tsv, one line per run
#         results/experiments/bursts-<ipc>-<even|burst>.txt, the latency of each
#         update in the last run, in us

. "$(dirname "$0")/common.sh"
runs=${1:-5}
rate=${2:-1000}
burst=${3:-500}
out=$saved/bursts.tsv

{
	machine
	echo "# $rate updates per second; in bursts: $burst at a time"
} >"$out"
for ((i = 1; i <= runs; i++)); do
	for variant in shm:shm unix:unix-sock net:net-sock; do
		ipc=${variant%:*}
		cd "$root/io-intensive/${variant#*:}"
		for mode in even burst; do
			size=1
			[ "$mode" = even ] || size=$burst
			PACE_RATE=$rate PACE_BURST=$size \
				LD_PRELOAD=$bin/experiments/libpace.so \
				taskset -c "$other_cpu" "$bin/io-intensive/io-$ipc-producer" \
				>/dev/null &
			producer=$!
			pids+=("$producer")
			sleep 0.3
			taskset -c "$target_cpu" "$bin/io-intensive/io-$ipc-consumer" \
				>/dev/null
			wait "$producer"

			sed -E 's/.*latency: ([0-9]+) ns.*/\1/' updates.log >"$tmp/latency"
			[ "$(wc -l <"$tmp/latency")" -eq 10000 ] || {
				echo "$ipc: updates are missing" >&2
				exit 1
			}
			printf '%s, %s\t' "$ipc" \
				"$([ "$mode" = even ] && echo "evenly spaced" || echo "in bursts")" >>"$out"
			sort -n "$tmp/latency" |
				awk -f "$root/experiments/latency.awk" >>"$out"
			tail -n 1 "$out"
			awk '{ printf "%.0f\n", $1 / 1000 }' "$tmp/latency" \
				>"$saved/bursts-$ipc-$mode.txt"
		done
	done
done

echo
summary "$out" "| Producer | Median (ms) | p99 (ms) | Maximum (ms) |"
