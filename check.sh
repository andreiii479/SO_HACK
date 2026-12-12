#!/bin/bash
# Check everything that can break: the observer, the captures and the report.
#
# Usage: ./check.sh [--no-tests]
#   --no-tests: skip the tests of the observer, the only part that needs root
# Needs: jq, gnuplot

set -euo pipefail

cd "$(dirname "$0")"
failed=0

report() {
	if [ "$1" -eq 0 ]; then
		echo "ok   $2"
	else
		echo "BAD  $2"
		failed=1
	fi
}

# Print what is wrong in a capture, one problem per line.
capture_problems() {
	jq -rs '
		def total(f): map(f) | add;
		["timestamp", "pid", "elapsed_ms", "alive_ms", "cpu_time_ms",
		 "cpu_percent", "context_switches", "on_cpu_ms", "off_cpu_time_ms",
		 "runnable_delay_ms", "runnable_in_ms", "blocked_ms",
		 "blocked_in_ms", "current_wait", "current_call", "woken_by",
		 "syscall_count", "syscall_errors", "unmatched_exits",
		 "start_failures", "syscall_duration_histogram", "syscalls",
		 "futex_ops"] as $fields
		| (map($fields - keys) | add | unique) as $missing
		| if $missing != [] then
			"no \($missing | join(", ")): captured with an older observer"
		else
			(if total(.syscall_count) == 0 then "no system calls" else empty end),
			(if total(.start_failures) > 0 then "start failures" else empty end),
			(.[] | select(.syscall_count !=
				(.syscall_duration_histogram | add))
			 | "second \(.timestamp): the histogram does not match the total"),
			(.[] | select(.syscall_count != ([.syscalls[].count] | add // 0))
			 | "second \(.timestamp): the breakdown does not match the total"),
			# The error of a call that began before the observer is only
			# in the total.
			(if total(.unmatched_exits) == 0 and total(.syscall_errors) !=
				total([.syscalls[].errors] | add // 0)
			 then "the errors do not match" else empty end),
			# The programs have one thread.
			(.[] | select((.on_cpu_ms + .runnable_delay_ms + .blocked_ms
				- .alive_ms | fabs) > 0.1)
			 | "second \(.timestamp): the states do not add up"),
			(.[] | select(.alive_ms > .elapsed_ms + 2)
			 | "second \(.timestamp): the thread lived longer than the interval")
		end' "$1" 2>&1
}

if [ "${1:-}" != --no-tests ]; then
	for test in close-errors private-mutex known-answer; do
		echo "== tests/$test.sh"
		status=0
		"./tests/$test.sh" || status=1
		report $status "tests/$test.sh"
	done
	echo
fi

echo "== Captures"
for workload in market-data cpu-intensive io-intensive; do
	for ipc in shm unix net; do
		for role in consumer producer; do
			file=results/$workload-$ipc-$role.json
			problems="the file is missing"
			[ ! -f "$file" ] || problems=$(capture_problems "$file")
			[ -z "$problems" ] || echo "$problems"
			report "$([ -z "$problems" ]; echo $?)" "$file"
		done
	done
done
[ ! -f results/origin.txt ] || cat results/origin.txt

echo
echo "== Report"
status=0
./tables.sh || status=1
report $status "the tables in the report are made from these captures"
status=0
charts=$(./plot.sh 2>&1) || status=1
! grep -E "^Skipped" <<<"$charts" || status=1
report $status "plot.sh draws all the charts"

echo
if [ $failed -eq 0 ]; then
	echo PASS
else
	echo FAIL
fi
exit $failed
