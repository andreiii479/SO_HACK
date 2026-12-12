#!/bin/bash
# Build everything, make all 18 captures, check them and draw the charts. Takes
# about 5 minutes.
#
# Usage:  ./run.sh
#         ./run.sh <workload> <ipc> [role]   only one capture, see run-one.sh
# Needs:  jq, gnuplot (sudo apt install jq gnuplot-nox)
# Output: results/*.json, results/*-latency.txt, results/origin.txt, plots/
#
# The report uses the copies in submission/, which this script does not change.
# The experiments are separate scripts, in experiments/. Their charts are drawn
# again from the saved files in results/experiments/.

set -euo pipefail

cd "$(dirname "$0")"
[ $# -eq 0 ] || exec ./run-one.sh "$@"

bazel build //...
[ "$(id -u)" -eq 0 ] || sudo -v

mkdir -p results
{
	echo "commit: $(git rev-parse --short HEAD)"
	echo "uncommitted changes to the programs: $(git diff --quiet HEAD -- \
		observer market-data cpu-intensive io-intensive run-one.sh &&
		echo no || echo yes)"
	echo "system: $(. /etc/os-release && echo "$PRETTY_NAME"), Linux $(uname -r)"
	echo "processor: $(sed -n 's/^model name.*: //p' /proc/cpuinfo | head -n 1), $(nproc) CPUs"
	echo "started: $(date '+%F %T')"
} >results/origin.txt.tmp

for workload in market-data cpu-intensive io-intensive; do
	for ipc in shm unix net; do
		for role in consumer producer; do
			./run-one.sh "$workload" "$ipc" "$role"
		done
	done
done
mv results/origin.txt.tmp results/origin.txt

./plot.sh
./check.sh --captures results
