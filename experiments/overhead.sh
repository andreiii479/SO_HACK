#!/bin/bash
# Usage: ./experiments/overhead.sh [RUNS]
# How much do the observer and strace slow a program down? The runs alternate
# between the conditions, so a change in the system affects all of them.
# Output: results/experiments/overhead-*.tsv, one line per run

. "$(dirname "$0")/common.sh"
runs=${1:-10}
need_root

# Run $target under one of the conditions.
run_with() {
	case $1 in
	"nothing") ;;
	"the observer") observe /dev/null ;;
	# It watches this script, so it only has to ignore the program.
	"the observer, on another process") observe /dev/null $$ ;;
	"strace -c")
		$sudo strace -f -c -p "$target" -o /dev/null 2>"$tmp/log" &
		tool=$!
		wait_for_text attached "$tmp/log"
		;;
	esac
	resume_and_wait
	stop_tool
}

# Real programs: the consumer of a workload, started after the producer.
# Usage: measure_consumer <workload directory> <program prefix>
measure_consumer() {
	local out=$saved/overhead-$2.tsv i condition

	machine >"$out"
	for ((i = 1; i <= runs; i++)); do
		for condition in "nothing" "the observer" "strace -c"; do
			cd "$root/$1"
			taskset -c "$other_cpu" "$bin/${1%/*}/$2-producer" >/dev/null &
			pids+=("$!")
			sleep 0.5
			start_paused "$target_cpu" "$bin/${1%/*}/$2-consumer"
			run_with "$condition"
			printf '%s\t%s\n' "$condition" "$run_ms" | tee -a "$out"
		done
	done
}

measure_loop() {
	local out=$saved/overhead-loop.tsv i condition calls

	machine >"$out"
	for ((i = 1; i <= runs; i++)); do
		for condition in "nothing" "the observer, on another process" \
			"the observer" "strace -c"; do
			calls=5000000
			[ "$condition" != "strace -c" ] || calls=100000
			start_paused "$target_cpu" "$bin/experiments/syscall-loop" "$calls"
			run_with "$condition"
			printf '%s\t%s\n' "$condition" "$(cat "$tmp/stdout")" |
				tee -a "$out"
		done
	done
}

# The kernel can also measure each eBPF program. This slows them down a little,
# so it is a separate run.
measure_programs() {
	local out=$saved/overhead-programs.tsv

	machine >"$out"
	$sudo sysctl -q kernel.bpf_stats_enabled=1
	start_paused "$target_cpu" "$bin/experiments/syscall-loop" 5000000
	observe /dev/null
	resume_and_wait
	$sudo bpftool -j prog show >"$tmp/programs"
	$sudo sysctl -q kernel.bpf_stats_enabled=0
	stop_tool
	jq -r '.[] | select((.name // "" | startswith("on_")) and .run_cnt > 0)
		| [.name, .run_cnt, (.run_time_ns / .run_cnt | round)] | @tsv' \
		"$tmp/programs" >>"$out"
}

measure_loop
measure_consumer io-intensive/unix-sock io-unix
measure_consumer cpu-intensive/net-sock cpuint-net
measure_programs

echo
summary "$saved/overhead-loop.tsv" "| getppid loop, with | Time per call (ns) |"
echo
summary "$saved/overhead-io-unix.tsv" "| io-intensive unix consumer, with | Run time (ms) |"
echo
summary "$saved/overhead-cpuint-net.tsv" "| cpu-intensive net consumer, with | Run time (ms) |"
echo
echo "| eBPF program | Runs | Average time (ns) |"
echo "| --- | --- | --- |"
grep -v '^#' "$saved/overhead-programs.tsv" | awk -F '\t' '{ printf "| %s | %s | %s |\n", $1, $2, $3 }'
