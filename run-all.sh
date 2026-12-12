#!/bin/bash
# Make all the captures again, then everything that depends on them: the charts
# and the tables in the report. Takes about 5 minutes.
#
# Usage:  ./run-all.sh
# Output: results/*.json, results/*-latency.txt, results/origin.txt, plots/
#
# The text of the report also contains numbers. Read it again after this.

set -euo pipefail

cd "$(dirname "$0")"
[ "$(id -u)" -eq 0 ] || sudo -v

{
	echo "commit: $(git rev-parse --short HEAD)"
	echo "uncommitted changes to the programs: $(git diff --quiet HEAD -- \
		observer market-data cpu-intensive io-intensive run.sh &&
		echo no || echo yes)"
	echo "system: $(. /etc/os-release && echo "$PRETTY_NAME"), Linux $(uname -r)"
	echo "processor: $(sed -n 's/^model name.*: //p' /proc/cpuinfo | head -n 1), $(nproc) CPUs"
	echo "started: $(date '+%F %T')"
} >results/origin.txt.tmp

for workload in market-data cpu-intensive io-intensive; do
	for ipc in shm unix net; do
		for role in consumer producer; do
			./run.sh "$workload" "$ipc" "$role"
		done
	done
done
mv results/origin.txt.tmp results/origin.txt

./plot.sh
./tables.sh --update
./check.sh --no-tests
