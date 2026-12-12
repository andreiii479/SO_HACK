#!/bin/bash
# Usage: ./experiments/cost.sh
# How much CPU time does a system call cost for each message? The duration of a
# call also includes two kinds of waiting, and the observer measures both for
# each system call, so they can be subtracted.
# Uses the captures in results/, made on this machine by run.sh. Each program
# transfers 10000 messages.
# Output: results/experiments/cost.tsv
# Columns: program, role, call, time in the calls, blocked, waiting (ms), messages

. "$(dirname "$0")/common.sh"
out=$saved/cost.tsv

machine | sed 's/, programs on.*//' >"$out"
while read -r workload ipc role call; do
	printf '%s\t%s\t%s\t' "$workload" "$ipc $role" "$call" >>"$out"
	jq -rs --arg call "$call" '
		if all(has("runnable_in_ms")) then
			[(map(.syscalls[$call].total_us // 0) | add / 1000),
			 (map(.blocked_in_ms[$call] // 0) | add),
			 (map(.runnable_in_ms[$call] // 0) | add)]
			| map(. * 1000 | round / 1000) + [10000] | @tsv
		else
			error("captured with an older observer; run run.sh again")
		end' "$root/results/$workload-$ipc-$role.json" >>"$out"
done <<-'EOT'
	cpu-intensive net producer sendto
	cpu-intensive unix producer writev
	io-intensive net producer sendto
	io-intensive unix producer sendto
	io-intensive shm producer futex
	io-intensive shm consumer fsync
EOT
grep -v '^#' "$out"
