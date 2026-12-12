#!/bin/bash
# Usage: ./tests/private-mutex.sh
# Checks that the observer shows a process that hangs, even if it was already
# hanging when the observer started. The test program waits for a mutex that
# another process has unlocked, but the mutex is private to one process.

set -euo pipefail

sudo=sudo
[ "$(id -u)" -eq 0 ] && sudo=

cd "$(dirname "$0")/.."
bazel build //observer //tests:private-mutex >/dev/null 2>&1 || {
	echo "Build failed; run 'bazel build //...' to see why." >&2
	exit 1
}
[ -z "$sudo" ] || sudo -v

dir=$(mktemp -d)
pids=()
cleanup() {
	kill "${pids[@]}" 2>/dev/null || true
	rm -rf "$dir"
}
trap cleanup EXIT

./bazel-bin/tests/private-mutex >"$dir/child" &
pids+=("$!")
sleep 2 # the mutex is unlocked after 1 second
child=$(cat "$dir/child")
pids+=("$child")

# timeout always reports a failure.
$sudo timeout -s INT 4 ./bazel-bin/observer/observer "$child" \
	>"$dir/out" 2>"$dir/log" || true

last=$(tail -n 1 "$dir/out")
[ -n "$last" ] || {
	echo "FAIL: no output from the observer:" >&2
	cat "$dir/log" >&2
	exit 1
}

echo "$last" | grep -oE '"blocked_in_ms":\{[^}]*\},"current_wait":\{[^}]*\}[^}]*\}' ||
	true
echo "$last" | grep -oE '"syscall_count":[0-9]+'
if echo "$last" | grep -qE '"current_wait":.*"futex_op":"FUTEX_WAIT_PRIVATE"'; then
	echo PASS
else
	echo FAIL
	exit 1
fi
