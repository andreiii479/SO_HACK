# Group a TSV by its first column, in order of appearance, and print the rows of a
# Markdown table with "median (min-max)" for each other column.
BEGIN { FS = "\t" }

/^#/ { next }

!($1 in runs) { order[++groups] = $1 }

{
	runs[$1]++
	for (c = 2; c <= NF; c++)
		value[$1, c, runs[$1]] = $c + 0
	columns = NF
}

function sort_list(n,    i, j, t) {
	for (i = 2; i <= n; i++)
		for (j = i; j > 1 && list[j] < list[j - 1]; j--) {
			t = list[j]
			list[j] = list[j - 1]
			list[j - 1] = t
		}
}

function show(v) {
	return v >= 100 ? sprintf("%.0f", v) : sprintf("%.3g", v)
}

END {
	for (g = 1; g <= groups; g++) {
		name = order[g]
		n = runs[name]
		line = "| " name " |"
		for (c = 2; c <= columns; c++) {
			for (i = 1; i <= n; i++)
				list[i] = value[name, c, i]
			sort_list(n)
			middle = n % 2 ? list[(n + 1) / 2] : (list[n / 2] + list[n / 2 + 1]) / 2
			line = line sprintf(" %s (%s-%s) |", show(middle), show(list[1]), show(list[n]))
		}
		print line
	}
}
