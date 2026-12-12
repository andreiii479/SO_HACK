#!/bin/bash
# Draw the charts from the results.
#
# Usage:  ./plot.sh [RESULTS PLOTS]
#         The folders to read and to write: results and plots by default. The
#         charts in REPORT.md are in submission/plots, made from
#         submission/results.
# Needs:  jq, gnuplot (sudo apt install jq gnuplot-nox)
# Output: plots/calls-vs-time.png  one run: which syscalls are frequent, which slow
#         plots/syscall-time.png   io-intensive: time spent in each kind of syscall
#         plots/histogram.png      all runs: how long the syscalls take
#         plots/time.png           all runs: running, or waiting for what
#         plots/competitor.png     experiments/competitor.sh: the median run of each
#                                  condition
#         plots/bursts.png         experiments/bursts.sh: latency of each update
#         plots/hang.png           experiments/hang.sh: the last 30 seconds of the
#                                  process that hung
#
# Missing or unusable result files are skipped with a message.

set -euo pipefail

for tool in jq gnuplot; do
	command -v "$tool" >/dev/null || {
		echo "Please install $tool" >&2
		exit 1
	}
done

cd "$(dirname "$0")"
results=${1:-results}
plots=${2:-plots}
mkdir -p "$plots"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

skip() {
	echo "Skipped in $1: $2" >&2
}

# Files made before the per-syscall breakdown was added have no "syscalls".
has_breakdown() {
	[ -f "$1" ] && jq -es 'any(has("syscalls"))' "$1" >/dev/null
}

has_calls() {
	[ -f "$1" ] && jq -es 'any(.syscall_count > 0)' "$1" >/dev/null
}

# Files made before the time accounting was added have no "on_cpu_ms".
has_times() {
	[ -f "$1" ] && jq -es 'any(has("on_cpu_ms"))' "$1" >/dev/null
}

# Run gnuplot on the script from stdin, with the settings shared by all charts.
# Usage: draw <output> <width> <height>
draw() {
	{
		cat <<-EOF
			set terminal pngcairo size 2*$2,2*$3 font "sans,11" \\
				fontscale 2 linewidth 2 background "#ffffff"
			set output "$plots/$1"
			dir = "$tmp/"
		EOF
		cat <<-'EOF'
			ink = "#191919"
			muted = "#666666"
			grid = "#e4e4e4"
			set datafile separator "\t"
			set style fill solid 1.0 border lc rgb "#ffffff"
			set border 0
			set tics scale 0 textcolor rgb muted
			set title textcolor rgb ink noenhanced
			set key bmargin center horizontal Left reverse samplen 1 \
				textcolor rgb ink
		EOF
		cat
	} | gnuplot
	echo "$plots/$1"
}

# Chart 1: the share of calls and the share of time of each syscall in one run.
plot_calls_vs_time() {
	local out=calls-vs-time.png run=io-intensive-shm-consumer
	local file=$results/$run.json

	has_breakdown "$file" || {
		skip "$out" "$run (no per-syscall breakdown)"
		return 0
	}

	# The three syscalls that take the most time, then all the others together.
	# Columns: row, name, % of calls, % of time
	jq -rs '
		[.[].syscalls // {} | to_entries[]] | group_by(.key)
		| map({name: .[0].key,
		       calls: (map(.value.count) | add),
		       time: (map(.value.total_us) | add)})
		| sort_by(-.time)
		| (map(.calls) | add) as $calls | (map(.time) | add) as $time
		| .[:3] + (.[3:] | if length > 0 then
			[{name: "\(length) others",
			  calls: (map(.calls) | add),
			  time: (map(.time) | add)}] else [] end)
		| to_entries[]
		| [.key, .value.name, 100 * .value.calls / $calls,
		   100 * .value.time / $time] | @tsv
	' "$file" >"$tmp/calls.tsv"

	draw "$out" 760 270 <<-'EOF'
		blue = "#257de0"
		unset key
		unset xtics
		set ytics textcolor rgb ink
		set yrange [3.6:-0.6]
		set xrange [0:118]
		set arrow from 0, graph 0 to 0, graph 1 nohead front lc rgb muted lw 0.5
		percent(v) = v < 0.05 ? "< 0.1%" : sprintf("%.1f%%", v)
		set multiplot layout 1,2 margins 0.11,0.98,0.04,0.74 spacing 0.12 \
			title "io-intensive, shm consumer: frequent is not the same as slow" \
			font ",12" textcolor rgb ink offset 0,-0.5
		do for [col = 3:4] {
			set title (col == 3 ? "Share of calls" : "Share of syscall time") \
				textcolor rgb muted offset 0,-0.5
			plot dir."calls.tsv" using \
				(0):1:(0):(column(col)):($1 - 0.28):($1 + 0.28):ytic(2) \
				with boxxyerror lc rgb blue, \
				"" using (column(col) + 1.5):1:(percent(column(col))) \
				with labels left textcolor rgb ink
		}
		unset multiplot
	EOF
}

# Chart 2: the time spent in each kind of syscall by the io-intensive programs.
plot_syscall_time() {
	local out=syscall-time.png row=0 ipc role run

	: >"$tmp/time.tsv"
	: >"$tmp/time-total.tsv"
	for role in consumer producer; do
		for ipc in shm unix net; do
			run=io-intensive-$ipc-$role
			if ! has_breakdown "$results/$run.json"; then
				skip "$out" "$run (no per-syscall breakdown)"
				continue
			fi

			# accept is left out: it only waits for run-one.sh to start
			# the consumer.
			# Columns: row, start, end, kind (1-4), in seconds
			jq -rs --argjson row "$row" '
				def kind: if . == "fsync" then 0
					elif . == "futex" then 1
					elif . == "sendto" or . == "recvfrom" then 2
					else 3 end;
				reduce (.[].syscalls // {} | to_entries[]
					| select(.key != "accept")) as $e ([0, 0, 0, 0];
					.[$e.key | kind] += $e.value.total_us / 1e6)
				| . as $t | range(4) | select($t[.] > 0)
				| [$row, ($t[:.] | add // 0), ($t[:. + 1] | add), . + 1]
				| @tsv
			' "$results/$run.json" >>"$tmp/time.tsv"
			printf '%s\t%s %s\t%s\n' "$row" "$ipc" "$role" \
				"$(tail -n 1 "$tmp/time.tsv" | cut -f 3)" \
				>>"$tmp/time-total.tsv"
			row=$((row + 1))
		done
	done
	[ "$row" -gt 0 ] || return 0

	draw "$out" 760 $((150 + 34 * row)) <<-'EOF'
		color(k) = word("#257de0 #f47230 #00b894 #b4b4b4", k)
		kinds = "'fsync (log file)' 'futex (shm)' 'sendto, recvfrom (sockets)' others"
		stats dir."time-total.tsv" using 3 name "T" nooutput
		stats dir."time-total.tsv" using 1 name "R" nooutput
		set title "io-intensive: where the time inside system calls goes"
		set xlabel "Seconds (without accept, which waits for run-one.sh)" \
			textcolor rgb muted offset 0,0.5
		set ytics textcolor rgb ink
		set yrange [R_max + 0.6:-0.6]
		set xrange [0:T_max * 1.12]
		set grid xtics lt 1 lc rgb grid lw 0.5
		set style fill solid 1.0 border lc rgb "#ffffff"
		plot for [k = 1:4] dir."time.tsv" using \
			($4 == k ? ($2 + $3) / 2 : NaN):1:2:3:($1 - 0.3):($1 + 0.3) \
			with boxxyerror lc rgb color(k) title word(kinds, k), \
			dir."time-total.tsv" using ($3 + T_max * 0.012):1:(sprintf("%.2f s", $3)):ytic(2) \
			with labels left textcolor rgb ink notitle
	EOF
}

# Chart 3: the duration histogram of every run, as a share of its calls.
plot_histogram() {
	local out=histogram.png row=0 workload ipc role run

	: >"$tmp/hist.tsv"
	: >"$tmp/hist-rows.tsv"
	: >"$tmp/hist-groups.tsv"
	for workload in market-data cpu-intensive io-intensive; do
		printf '%s\t%s\n' "$row" "$workload" >>"$tmp/hist-groups.tsv"
		row=$((row + 1))
		for ipc in shm unix net; do
			for role in consumer producer; do
				run=$workload-$ipc-$role
				if ! has_calls "$results/$run.json"; then
					skip "$out" "$run (no system calls recorded)"
					continue
				fi

				# Columns: row, start, end, bucket (1-5), in %
				jq -rs --argjson row "$row" '
					map(.syscall_duration_histogram)
					| transpose | map(add)
					| add as $n | map(100 * . / $n) | . as $h
					| range(5) | select($h[.] > 0)
					| [$row, ($h[:.] | add // 0), ($h[:. + 1] | add), . + 1]
					| @tsv
				' "$results/$run.json" >>"$tmp/hist.tsv"
				printf '%s\t%s %s\t%s\n' "$row" "$ipc" "$role" \
					"$(jq -s 'map(.syscall_count) | add' "$results/$run.json")" \
					>>"$tmp/hist-rows.tsv"
				row=$((row + 1))
			done
		done
	done
	[ -s "$tmp/hist.tsv" ] || return 0

	draw "$out" 760 $((130 + 23 * row)) <<-'EOF'
		color(b) = word("#84b9f3 #519ced #257de0 #1b64be #0e3d7e", b)
		buckets = "'< 10 us' '< 100 us' '< 1 ms' '< 10 ms' '>= 10 ms'"
		stats dir."hist-rows.tsv" using 1 name "R" nooutput
		set title "How long the system calls take (share of the calls of each program)"
		set ytics textcolor rgb ink
		set yrange [R_max + 0.6:-0.6]
		# Labels outside the range are not drawn, so leave room for the counts.
		set xrange [0:120]
		set xtics 0, 20, 100
		set format x "%g%%"
		set grid xtics lt 1 lc rgb grid lw 0.5
		plot for [b = 1:5] dir."hist.tsv" using \
			($4 == b ? ($2 + $3) / 2 : NaN):1:2:3:($1 - 0.32):($1 + 0.32) \
			with boxxyerror lc rgb color(b) title word(buckets, b), \
			dir."hist-rows.tsv" using (101.5):1:(sprintf("%d calls", $3)):ytic(2) \
			with labels left textcolor rgb muted notitle, \
			dir."hist-groups.tsv" using (0):1:2 \
			with labels left textcolor rgb ink font ",12" notitle
	EOF
}

# Chart 4: where the time of every program goes, as a share of its run time.
plot_time() {
	local out=time.png row=0 workload ipc role run

	: >"$tmp/state.tsv"
	: >"$tmp/state-rows.tsv"
	: >"$tmp/state-groups.tsv"
	for workload in market-data cpu-intensive io-intensive; do
		printf '%s\t%s\n' "$row" "$workload" >>"$tmp/state-groups.tsv"
		row=$((row + 1))
		for ipc in shm unix net; do
			for role in consumer producer; do
				run=$workload-$ipc-$role
				if ! has_times "$results/$run.json"; then
					skip "$out" "$run (no time accounting)"
					continue
				fi

				# The pause and accept are left out: they only wait
				# for run-one.sh.
				# Columns: row, start, end, kind (1-6), in %, run
				# time in ms
				jq -rs --argjson row "$row" '
					def kind: if . == "fsync" then 2
						elif . == "futex" then 3
						elif IN("sendto", "recvfrom", "readv",
							"writev", "connect") then 4
						else 5 end;
					reduce (.[].blocked_in_ms | to_entries[]
						| select(.key | IN("stopped", "accept") | not)
					) as $e ([(map(.on_cpu_ms) | add),
						(map(.runnable_delay_ms) | add), 0, 0, 0, 0];
						.[$e.key | kind] += $e.value)
					| add as $ms | map(100 * . / $ms) | . as $t
					| range(6) | select($t[.] > 0)
					| [$row, ($t[:.] | add // 0), ($t[:. + 1] | add),
					   . + 1, $ms] | @tsv
				' "$results/$run.json" >>"$tmp/state.tsv"
				printf '%s\t%s %s\t%s\n' "$row" "$ipc" "$role" \
					"$(tail -n 1 "$tmp/state.tsv" | cut -f 5)" \
					>>"$tmp/state-rows.tsv"
				row=$((row + 1))
			done
		done
	done
	[ -s "$tmp/state.tsv" ] || return 0

	draw "$out" 760 $((140 + 23 * row)) <<-'EOF'
		# The waits have the same colors as in syscall-time.png.
		color(k) = word("#404040 #b5179e #257de0 #f47230 #00b894 #b4b4b4", k)
		kinds = "'on-CPU' 'waiting for a CPU' 'blocked: fsync' \
			'blocked: futex (shm)' 'blocked: sockets' 'blocked: others'"
		duration(ms) = ms < 1000 ? sprintf("%.1f ms", ms) : sprintf("%.1f s", ms / 1000)
		stats dir."state-rows.tsv" using 1 name "R" nooutput
		set title "Where the time of each program goes (share of its run time)"
		set key maxcols 3
		set ytics textcolor rgb ink
		set yrange [R_max + 0.6:-0.6]
		# Labels outside the range are not drawn, so leave room for the times.
		set xrange [0:115]
		set xtics 0, 20, 100
		set format x "%g%%"
		set grid xtics lt 1 lc rgb grid lw 0.5
		plot for [k = 1:6] dir."state.tsv" using \
			($4 == k ? ($2 + $3) / 2 : NaN):1:2:3:($1 - 0.32):($1 + 0.32) \
			with boxxyerror lc rgb color(k) title word(kinds, k), \
			dir."state-rows.tsv" using (101.5):1:(duration($3)):ytic(2) \
			with labels left textcolor rgb muted notitle, \
			dir."state-groups.tsv" using (0):1:2 \
			with labels left textcolor rgb ink font ",12" notitle
	EOF
}

# Chart 5: the same program, alone and with another one on its core.
plot_competitor() {
	local out=competitor.png file=$results/experiments/competitor.tsv row=0 condition

	[ -f "$file" ] || {
		skip "$out" "no results from experiments/competitor.sh"
		return 0
	}

	: >"$tmp/competitor.tsv"
	for condition in "alone" "with a competitor"; do
		# Sorted by run time, so the middle line is the median run.
		# Columns: row, condition, run time, on-CPU, waiting, in seconds
		awk -F '\t' -v name="$condition" '$1 == name' "$file" |
			sort -t "$(printf '\t')" -k 2 -n |
			awk -F '\t' -v row="$row" '
				{ line[NR] = row "\t" $1 "\t" $2 / 1000 "\t" $3 / 1000 "\t" $4 / 1000 }
				END { print line[int((NR + 1) / 2)] }' >>"$tmp/competitor.tsv"
		row=$((row + 1))
	done

	draw "$out" 760 200 <<-'EOF'
		# The same colors as in time.png.
		file = dir."competitor.tsv"
		stats file using 3 name "T" nooutput
		set title "cpu-intensive net consumer: the extra time is spent waiting for a CPU"
		set xlabel "Seconds" textcolor rgb muted offset 0,0.5
		set ytics textcolor rgb ink
		set yrange [1.6:-0.6]
		set xrange [0:T_max * 1.12]
		set grid xtics lt 1 lc rgb grid lw 0.5
		plot file using ($4 / 2):1:(0):4:($1 - 0.3):($1 + 0.3) \
			with boxxyerror lc rgb "#404040" title "on-CPU", \
			"" using ($4 + $5 / 2):1:4:($4 + $5):($1 - 0.3):($1 + 0.3) \
			with boxxyerror lc rgb "#b5179e" title "waiting for a CPU", \
			"" using ($3 + T_max * 0.012):1:(sprintf("%.1f s", $3)):ytic(2) \
			with labels left textcolor rgb ink notitle
	EOF
}

# Chart 6: how old each update is, at the same average rate.
plot_bursts() {
	local out=bursts.png ipc mode

	for ipc in shm unix net; do
		for mode in even burst; do
			[ -f "$results/experiments/bursts-$ipc-$mode.txt" ] || {
				skip "$out" "no results from experiments/bursts.sh"
				return 0
			}
			# 2000 updates from the middle of the run.
			# Columns: update, latency in ms
			awk 'NR > 4000 && NR <= 6000 { print NR "\t" $1 / 1000 }' \
				"$results/experiments/bursts-$ipc-$mode.txt" \
				>"$tmp/bursts-$ipc-$mode.tsv"
		done
	done

	draw "$out" 760 330 <<-'EOF'
		set multiplot layout 1,3 margins 0.08,0.98,0.3,0.76 spacing 0.04 \
			title "How old each update is: 1000 updates per second, sent in two ways" \
			font ",12" textcolor rgb ink offset 0,-0.5
		set xrange [4000:6000]
		set xtics 4500, 1000
		set grid ytics lt 1 lc rgb grid lw 0.5
		stats dir."bursts-shm-burst.tsv" using 2 name "A" nooutput
		stats dir."bursts-unix-burst.tsv" using 2 name "B" nooutput
		stats dir."bursts-net-burst.tsv" using 2 name "C" nooutput
		top = A_max > B_max ? A_max : B_max
		top = C_max > top ? C_max : top
		set yrange [0:top * 1.05]
		set ylabel "Latency (ms)" textcolor rgb muted offset 1,0
		do for [ipc in "shm unix net"] {
			set title ipc textcolor rgb muted offset 0,-0.5
			set xlabel "Update number" textcolor rgb muted offset 0,0.5
			if (ipc eq "unix") {
				set key at screen 0.5, 0.06 center horizontal maxrows 1 width 2
			} else {
				unset key
			}
			plot dir."bursts-".ipc."-burst.tsv" using 1:2 with lines \
				lc rgb "#257de0" lw 1 title "in bursts", \
				dir."bursts-".ipc."-even.tsv" using 1:2 with lines \
				lc rgb "#404040" lw 1 title "evenly spaced"
			unset ylabel
			set format y ""
		}
		unset multiplot
	EOF
}

# Chart 7: the states of the process that hung, second by second.
plot_hang() {
	local out=hang.png file=$results/experiments/hang.json calls

	[ -f "$file" ] || {
		skip "$out" "no results from experiments/hang.sh"
		return 0
	}

	# Columns: second, kind (1-3), start, end, in %
	jq -rs 'to_entries | .[-30:][] | (.key + 1) as $second | .value
		| [.on_cpu_ms, .runnable_delay_ms, .blocked_ms]
		| add as $ms | map(100 * . / $ms) | . as $t
		| range(3) | select($t[.] > 0)
		| [$second, . + 1, ($t[:.] | add // 0), ($t[:. + 1] | add)] | @tsv
	' "$file" >"$tmp/hang.tsv"
	calls=$(jq -s '.[-30:] | map(.syscall_count) | add' "$file")

	{
		echo "calls = $calls"
		cat <<-'EOF'
			# The same colors as in time.png.
			file = dir."hang.tsv"
			color(k) = word("#404040 #b5179e #f47230", k)
			kinds = "'on-CPU' 'waiting for a CPU' 'blocked: futex'"
			stats file using 1 name "S" nooutput
			set title "The hang in cpu-intensive shm, second by second"
			set xlabel sprintf("Second of the capture (system calls in all %d seconds: %d)", \
				S_max - S_min + 1, calls) textcolor rgb muted offset 0,0.5
			set xrange [S_min - 0.6:S_max + 0.6]
			set xtics 5
			set yrange [0:100]
			set ytics 0, 25, 100
			set format y "%g%%"
			set grid ytics lt 1 lc rgb grid lw 0.5
			plot for [k = 1:3] file using \
				($2 == k ? $1 : NaN):3:($1 - 0.45):($1 + 0.45):3:4 \
				with boxxyerror lc rgb color(k) title word(kinds, k)
		EOF
	} | draw "$out" 760 300
}

plot_calls_vs_time
plot_syscall_time
plot_histogram
plot_time
plot_competitor
plot_bursts
plot_hang
