#!/bin/bash
# Usage: ./experiments/hang.sh [ATTEMPTS]
# Captures the bug in the original cpu-intensive shm producer (DETAILS.md, section
# 5). Takes the original file from Git, adds CPU load, and repeats until a process
# hangs. A crash is also possible, and is counted separately.
# Output: results/experiments/hang.json, the capture of the process that hung

. "$(dirname "$0")/common.sh"
attempts=${1:-10}
fix=93f3a4f # the commit that fixed the producer
need_root

mkdir -p "$tmp/src"
git show "$fix^:cpu-intensive/shm/producer.c" >"$tmp/src/producer.c"
cc -O0 -pthread -I cpu-intensive/shm -o "$tmp/producer" \
	"$tmp/src/producer.c" cpu-intensive/shm/collatz.c

for cpu in "$target_cpu" "$other_cpu"; do
	for _ in 1 2; do
		taskset -c "$cpu" sh -c 'while :; do :; done' &
		pids+=("$!")
	done
done

is_hung() {
	tail -n 1 "$1" | jq -e '.syscall_count == 0 and
		(.current_wait.blocked_in_ms.futex // 0) > 5000' >/dev/null 2>&1
}

hung=0 crashed=0 finished=0
for ((i = 1; i <= attempts; i++)); do
	start_paused "$other_cpu" "$tmp/producer"
	producer=$target
	observe "$tmp/producer.json"
	producer_tool=$tool
	kill -CONT "$producer"
	sleep 0.2
	start_paused "$target_cpu" "$bin/cpu-intensive/cpuint-shm-consumer"
	consumer=$target
	observe "$tmp/consumer.json"
	kill -CONT "$consumer"

	result=
	while [ -z "$result" ]; do
		sleep 1
		if is_hung "$tmp/producer.json"; then
			result=hung
			cp "$tmp/producer.json" "$saved/hang.json"
		elif is_hung "$tmp/consumer.json"; then
			result=hung
			cp "$tmp/consumer.json" "$saved/hang.json"
		else
			for pid in "$producer" "$consumer"; do
				kill -0 "$pid" 2>/dev/null && continue
				result=finished
				wait "$pid" || result=crashed
				break
			done
		fi
	done
	echo "attempt $i: $result"
	eval "$result=\$(($result + 1))"

	stop_tool
	tool=$producer_tool
	stop_tool
	kill -KILL "$producer" "$consumer" 2>/dev/null || true
	wait "$producer" "$consumer" 2>/dev/null || true
	[ "$result" != hung ] || break
done

echo "hung: $hung, crashed: $crashed, finished: $finished"
[ "$hung" -eq 0 ] || tail -n 1 "$saved/hang.json" |
	jq -c '{pid, syscall_count, on_cpu_ms, blocked_ms, current_wait}'
