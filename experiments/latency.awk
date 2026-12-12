# Input: one latency per line, in ns, sorted (sort -n).
# Output: median, p99 and maximum, in ms, separated by tabs.
# The p-th percentile is the smallest value with at least p% of the values less
# than or equal to it (the "nearest rank"), so it is always a measured value.
function percentile(p,    rank) {
	rank = int(NR * p / 100)
	if (rank < NR * p / 100)
		rank++
	return value[rank] / 1e6
}

{ value[NR] = $1 }

END {
	if (!NR)
		exit 1
	printf "%g\t%g\t%g\n", percentile(50), percentile(99), value[NR] / 1e6
}
