#!/bin/bash
# The tables in REPORT.md and DETAILS.md that are between these two comments are
# made from the files in submission/results/, so they cannot contain old numbers:
#   <!-- table: NAME (made by tables.sh) -->
#   <!-- end -->
#
# Usage: ./tables.sh            check them; fails if one is different
#        ./tables.sh --update   write them
# Needs: jq

set -euo pipefail

cd "$(dirname "$0")"
results=submission/results
saved=$results/experiments

rows() {
	awk -f experiments/summary.awk "$1"
}

# Every capture: the number of calls and the histogram, for the whole run.
table_calls() {
	local workload ipc role

	echo "| Workload | IPC | Role | Calls | <10us | <100us | <1ms | <10ms | >=10ms |"
	echo "| -------- | --- | ---- | ----: | ----: | -----: | ---: | ----: | -----: |"
	for workload in market-data cpu-intensive io-intensive; do
		for ipc in shm unix net; do
			for role in consumer producer; do
				jq -rs --arg name "$workload | $ipc | $role" '
					"| \($name) | \(map(.syscall_count) | add) | " +
					(map(.syscall_duration_histogram) | transpose
					 | map(add | tostring) | join(" | ")) + " |"
				' "$results/$workload-$ipc-$role.json"
			done
		done
	done
}

# Print the median, p99 and maximum of a list of latencies, in ms.
latency_cells() {
	sort -n | awk -f experiments/latency.awk |
		awk -F '\t' '{ for (i = 1; i <= 3; i++) printf " %.*f ms |", ($i < 1000), $i }'
}

table_latency() {
	local ipc

	echo "| IPC | Median | p99 | Maximum |"
	echo "| --- | -----: | --: | ------: |"
	for ipc in shm unix net; do
		echo "| $ipc |$(latency_cells <"$results/io-intensive-$ipc-latency.txt")"
		# See the text under the table.
		[ "$ipc" != shm ] ||
			echo "| shm, without the first 101 updates |$(tail -n +102 \
				"$results/io-intensive-shm-latency.txt" | latency_cells)"
	done
}

# The queue is the median latency multiplied by the updates per second (the fsync
# calls in second 2 of the capture).
table_queue() {
	local ipc skip median p99 rate

	echo "| IPC | Median latency | p99 | Updates per second | Estimated queue |"
	echo "| --- | -------------: | --: | -----------------: | --------------: |"
	for ipc in shm unix net; do
		skip=0
		# See section 3 of DETAILS.md.
		[ "$ipc" != shm ] || skip=101
		read -r median p99 _ < <(tail -n +$((skip + 1)) \
			"$results/io-intensive-$ipc-latency.txt" |
			sort -n | awk -f experiments/latency.awk)
		rate=$(jq -s '.[1].syscalls.fsync.count' \
			"$results/io-intensive-$ipc-consumer.json")
		awk -v ipc="$ipc" -v median="$median" -v p99="$p99" -v rate="$rate" '
			BEGIN {
				printf "| %s | %.*f ms | %.*f ms | %d | %.0f |\n", ipc,
					(median < 1000), median, (p99 < 1000), p99,
					rate, median * rate / 1000
			}'
	done
}

table_cost() {
	echo "| Program | Call | Time in the calls | Blocked | Waiting for a CPU | On-CPU, per message |"
	echo "| ------- | ---- | ----------------: | ------: | ----------------: | ------------------: |"
	grep -v '^#' "$saved/cost.tsv" | awk -F '\t' '{
		printf "| `%s` %s | `%s` | %.1f ms | %.1f ms | %.1f ms | %.2f us |\n",
			$1, $2, $3, $4, $5, $6, ($4 - $5 - $6) * 1000 / $7 }'
}

table_competitor() {
	echo "| Condition | Run time (ms) | On-CPU (ms) | Waiting for a CPU (ms) | Blocked (ms) |"
	echo "| --------- | ------------: | ----------: | ---------------------: | -----------: |"
	rows "$saved/competitor.tsv"
}

table_overhead_loop() {
	echo "| \`getppid\` in a loop, with | Time per call (ns) |"
	echo "| ------------------------- | -----------------: |"
	rows "$saved/overhead-loop.tsv"
}

table_overhead_programs() {
	echo "| Run time (ms), with | \`io-intensive\` unix consumer | \`cpu-intensive\` net consumer |"
	echo "| ------------------- | ---------------------------: | ----------------------------: |"
	paste -d '|' <(rows "$saved/overhead-io-unix.tsv" | sed 's/ |$/ /') \
		<(rows "$saved/overhead-cpuint-net.tsv" | cut -d '|' -f 3-)
}

table_fsync() {
	echo "| The log is flushed | Run time (ms) | In \`fsync\` (ms) | The rest (ms) |"
	echo "| ------------------ | ------------: | -------------: | ------------: |"
	rows "$saved/fsync.tsv"
}

table_bursts() {
	echo "| Producer | Median (ms) | p99 (ms) | Maximum (ms) |"
	echo "| -------- | ----------: | -------: | -----------: |"
	rows "$saved/bursts.tsv"
}

# Print the file with its tables made again.
generate() {
	local line name

	while IFS= read -r line; do
		printf '%s\n' "$line"
		[[ $line =~ ^'<!-- table: '([a-z_]+)' ' ]] || continue
		name=${BASH_REMATCH[1]}
		"table_$name"
		while IFS= read -r line && [ "$line" != "<!-- end -->" ]; do
			:
		done
		printf '%s\n' "$line"
	done <"$1"
}

new=$(mktemp)
trap 'rm -f "$new"' EXIT
status=0
for file in REPORT.md DETAILS.md; do
	generate "$file" >"$new"
	if cmp -s "$file" "$new"; then
		echo "$file: the tables match the results"
	elif [ "${1:-}" = --update ]; then
		cat "$new" >"$file"
		echo "$file: tables updated"
	else
		echo "$file: the tables do not match the results (./tables.sh --update):" >&2
		diff "$file" "$new" >&2 || true
		status=1
	fi
done
exit $status
