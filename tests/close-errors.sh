#!/bin/bash
# Usage: ./tests/close-errors.sh
# Checks that the observer counts each error once. The test program makes 5
# close(-1) calls, so the total and the "close" entry must both have 5 errors.

set -euo pipefail

expected=5

sudo=sudo
[ "$(id -u)" -eq 0 ] && sudo=

cd "$(dirname "$0")/.."
bazel build //observer //tests:close-errors >/dev/null 2>&1 || {
	echo "Build failed; run 'bazel build //...' to see why." >&2
	exit 1
}
[ -z "$sudo" ] || sudo -v

dir=$(mktemp -d)
target=
cleanup() {
	[ -z "$target" ] || kill "$target" 2>/dev/null || true
	rm -rf "$dir"
}
trap cleanup EXIT

# Opened for reading and writing, so that opening it does not block.
mkfifo "$dir/go"
exec 3<>"$dir/go"

./bazel-bin/tests/close-errors <"$dir/go" &
target=$!
sleep 0.2

$sudo timeout -s INT 5 ./bazel-bin/observer/observer "$target" \
	>"$dir/out" 2>"$dir/log" &
observer=$!

for ((i = 0; i < 40; i++)); do
	grep -q "Watching PID" "$dir/log" && break
	sleep 0.1
done
grep -q "Watching PID" "$dir/log" || {
	echo "FAIL: the observer did not start:" >&2
	cat "$dir/log" >&2
	exit 1
}

echo go >&3
wait "$observer" || true # timeout always reports a failure

# Add up the last number of every match, over all the intervals.
sum() {
	{ grep -oE "$1" "$dir/out" || true; } | grep -oE '[0-9]+$' |
		awk '{ s += $1 } END { print s + 0 }' || true
}
total=$(sum '"syscall_errors":[0-9]+')
in_close=$(sum '"close":\{"count":[0-9]+,"errors":[0-9]+')

echo "syscall_errors: $total, syscalls.close.errors: $in_close (expected $expected and $expected)"
if [ "$total" -eq "$expected" ] && [ "$in_close" -eq "$expected" ]; then
	echo PASS
else
	echo FAIL
	exit 1
fi
