#!/bin/bash
# Show the output of the observer in a readable form, one line per second.
#
# Usage: ./live.sh <PID>   observe a running process until it ends (or Ctrl-C)
#        ./live.sh <file>  show a saved capture, for example
#                          results/experiments/hang.json
# Needs: jq

set -euo pipefail

usage() {
	echo "Usage: $0 <PID | capture.json>" >&2
	exit 1
}

# Read the JSON lines of the observer from stdin.
show() {
	jq -nr --unbuffered '
		def pad($width): tostring | " " * ($width - length) + .;
		def ms: round | pad(9);

		# The states as parts of a bar. The limits are rounded, not the parts,
		# so the bar always has the same length.
		def bar($width):
			(.on_cpu_ms / .alive_ms * $width | round) as $on
			| ((.on_cpu_ms + .runnable_delay_ms) / .alive_ms * $width
			   | round) as $ready
			| "#" * $on + "=" * ($ready - $on) + "." * ($width - $ready);

		# The call with the most blocked time. If the current wait is longer
		# than one interval, also how long it has lasted.
		def blocked_in:
			.current_wait as $wait
			| if .blocked_ms < 1 then "" else
				(.blocked_in_ms | to_entries | max_by(.value).key) as $call
				| ($wait.blocked_in_ms[$call]? // 0) as $so_far
				| $call
				  + (if $so_far > 0 and $wait.futex_op
				     then " (\($wait.futex_op))" else "" end)
				  + (if $so_far > .elapsed_ms
				     then ", for \($so_far / 100 | round / 10) s so far"
				     else "" end)
			  end;

		foreach inputs as $sample (0; . + 1; . as $second | $sample
			| if $second == 1 then
				"# on-CPU   = waiting for a CPU   . blocked",
				"",
				"second    calls  \("time" | " " * 18 + . + " " * 20)" +
				"on-CPU ms  wait ms  blocked ms  blocked in"
			  else empty end,
			  if .alive_ms == 0 then
				"The process has ended.", halt
			  else
				($second | pad(6)) + (.syscall_count | pad(9)) +
				"  [" + bar(40) + "]" + (.on_cpu_ms | ms) +
				(.runnable_delay_ms | ms) + "   " + (.blocked_ms | ms) +
				"  " + blocked_in
			  end)'
}

[ $# -eq 1 ] || usage

if [ -f "$1" ]; then
	show <"$1"
	exit
fi
[[ $1 =~ ^[0-9]+$ ]] || usage

root=$(cd "$(dirname "$0")" && pwd)
cd "$root"
bazel build //observer >/dev/null 2>&1 || {
	echo "Build failed; run 'bazel build //observer' to see why." >&2
	exit 1
}

sudo=sudo
[ "$(id -u)" -eq 0 ] && sudo=
[ -z "$sudo" ] || sudo -v

status=0
$sudo bazel-bin/observer/observer "$1" | show || status=$?
# The observer does not stop when the process ends. It stops when it writes the
# next line and nobody reads it: SIGPIPE, which is not an error here.
[ "$status" -ne 141 ] || status=0
exit "$status"
