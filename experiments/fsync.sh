#!/bin/bash
# Usage: ./experiments/fsync.sh [RUNS]
# If the observer says how long a program is in fsync, it also predicts how fast
# the program would be without it. This checks the prediction: the io-intensive
# unix consumer flushes its log after every update, every 10, or only at the end.
# Output: results/experiments/fsync.tsv, one line per run
# Columns: when it flushes, run time, time in fsync, the difference (ms)

. "$(dirname "$0")/common.sh"
runs=${1:-5}
out=$saved/fsync.tsv
need_root

machine >"$out"
cd "$root/io-intensive/unix-sock"
for ((i = 1; i <= runs; i++)); do
	# The consumer calls fsync 10001 times: the last one is at the end.
	for every in 1 10 10001; do
		taskset -c "$other_cpu" "$bin/io-intensive/io-unix-producer" \
			>/dev/null &
		pids+=("$!")
		sleep 0.5
		start_paused "$target_cpu" env "FSYNC_EVERY=$every" \
			"LD_PRELOAD=$bin/experiments/libskip-fsync.so" \
			"$bin/io-intensive/io-unix-consumer"
		observe "$tmp/samples"
		resume_and_wait
		sleep 1.2 # the last sample
		stop_tool

		case $every in
		1) printf 'every update (original)\t' ;;
		10) printf 'every 10 updates\t' ;;
		*) printf 'only at the end\t' ;;
		esac >>"$out"
		jq -rs --argjson run "$run_ms" '
			(map(.syscalls.fsync.total_us // 0) | add / 1000) as $fsync
			| [$run, $fsync, $run - $fsync]
			| map(. * 10 | round / 10) | @tsv' "$tmp/samples" >>"$out"
		tail -n 1 "$out"
	done
done

echo
summary "$out" "| Flushes the log | Run time (ms) | In fsync (ms) | The rest (ms) |"
