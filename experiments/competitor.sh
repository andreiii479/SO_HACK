#!/bin/bash
# Usage: ./experiments/competitor.sh [RUNS]
# The same program, with and without another program that computes on its core.
# Does the observer explain the extra run time? The program is the cpu-intensive
# net consumer, which never blocks. The runs alternate between the two conditions.
# Output: results/experiments/competitor.tsv, one line per run

. "$(dirname "$0")/common.sh"
runs=${1:-5}
out=$saved/competitor.tsv
need_root

machine >"$out"
for ((i = 1; i <= runs; i++)); do
	for condition in "alone" "with a competitor"; do
		taskset -c "$other_cpu" "$bin/cpu-intensive/cpuint-net-producer" \
			>/dev/null &
		pids+=("$!")
		sleep 0.5
		start_paused "$target_cpu" "$bin/cpu-intensive/cpuint-net-consumer"
		observe "$tmp/samples"
		competitor=
		if [ "$condition" != alone ]; then
			taskset -c "$target_cpu" sh -c 'while :; do :; done' &
			competitor=$!
			pids+=("$competitor")
		fi
		resume_and_wait
		[ -z "$competitor" ] || kill "$competitor"
		sleep 1.2 # the last sample
		stop_tool

		# The pause made by start_paused is left out.
		printf '%s\t%s\t' "$condition" "$run_ms" >>"$out"
		jq -rs '[(map(.on_cpu_ms) | add), (map(.runnable_delay_ms) | add),
			 (map(.blocked_ms - (.blocked_in_ms.stopped // 0)) | add)]
			| map(. * 10 | round / 10) | @tsv' "$tmp/samples" >>"$out"
		tail -n 1 "$out"
	done
done

echo
summary "$out" "| Condition | Run time (ms) | On-CPU (ms) | Waiting for a CPU (ms) | Blocked (ms) |"
