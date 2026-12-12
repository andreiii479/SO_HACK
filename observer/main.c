#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/types.h>
#include <bpf/libbpf.h>

#include "observer.h"
#include "observer.skel.h"

#define SAMPLE_INTERVAL_SEC 1

/* Indexed by syscall number; generated from the system headers. */
static const char *const syscall_names[SYSCALL_SLOTS] = {
#include "syscall_names.inc"
	[SYSCALL_OTHER] = "other",
};

static volatile sig_atomic_t stopping;

static void on_signal(int sign)
{
	(void)sign;
	stopping = 1;
}

static int parse_pid(const char *str, pid_t *pid)
{
	char *end;
	long val;

	errno = 0;
	val = strtol(str, &end, 10);
	if (errno || end == str || *end || val <= 0 || val > INT_MAX)
		return -1;

	*pid = (pid_t)val;
	return 0;
}

static void entry_add(struct syscall_entry *dst,
		      const struct syscall_entry *src)
{
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] += src->duration_hist[b];

	dst->total_ns += src->total_ns;
	dst->errors += src->errors;
}

static void entry_sub(struct syscall_entry *dst,
		      const struct syscall_entry *src)
{
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] -= src->duration_hist[b];

	dst->total_ns -= src->total_ns;
	dst->errors -= src->errors;
}

static void stats_add(struct syscall_stats *dst,
			  const struct syscall_stats *src)
{
	int b, nr;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] += src->duration_hist[b];

	dst->errors += src->errors;
	dst->unmatched_exits += src->unmatched_exits;
	dst->start_failures += src->start_failures;

	for (nr = 0; nr < SYSCALL_SLOTS; nr++)
		entry_add(&dst->by_syscall[nr], &src->by_syscall[nr]);
}

static void stats_sub(struct syscall_stats *dst,
			  const struct syscall_stats *src)
{
	/* TODO 5: dst -= src, field by field (see stats_add()). */
	int b, nr;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] -= src->duration_hist[b];

	dst->errors -= src->errors;
	dst->unmatched_exits -= src->unmatched_exits;
	dst->start_failures -= src->start_failures;

	for (nr = 0; nr < SYSCALL_SLOTS; nr++)
		entry_sub(&dst->by_syscall[nr], &src->by_syscall[nr]);
}

static int read_totals(const struct bpf_map *map, struct syscall_stats *percpu,
			   int ncpus, struct syscall_stats *total)
{
	__u32 zero = 0;
	int cpu;
	int err;

	/*
	 * TODO 6: stats is a PERCPU_ARRAY. Read key 0 into percpu (one entry
	 * per CPU) with bpf_map__lookup_elem() and sum all entries into total.
	 */
	err = bpf_map__lookup_elem(map, &zero, sizeof(zero), percpu,
				   ncpus * sizeof(*percpu), 0);
	if (err)
		return err;

	memset(total, 0, sizeof(*total));
	for (cpu = 0; cpu < ncpus; cpu++)
		stats_add(total, &percpu[cpu]);

	return 0;
}

static unsigned long long hist_count(const __u64 *hist)
{
	unsigned long long calls = 0;
	int b;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		calls += hist[b];

	return calls;
}

static void print_hist(const __u64 *hist)
{
	int b;

	printf("[");
	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		printf("%s%llu", b ? "," : "", (unsigned long long)hist[b]);
	printf("]");
}

/* Print the syscalls used in this interval as {"name":{...},...}. */
static void print_by_syscall(const struct syscall_entry *entries)
{
	const char *sep = "";
	int nr;

	printf("{");
	for (nr = 0; nr < SYSCALL_SLOTS; nr++) {
		const struct syscall_entry *e = &entries[nr];
		unsigned long long calls = hist_count(e->duration_hist);

		if (!calls)
			continue;

		/* The kernel may be newer than the headers we built with. */
		if (syscall_names[nr])
			printf("%s\"%s\":", sep, syscall_names[nr]);
		else
			printf("%s\"syscall_%d\":", sep, nr);

		printf("{\"count\":%llu,\"errors\":%llu,\"total_us\":%llu",
		       calls, (unsigned long long)e->errors,
		       (unsigned long long)e->total_ns / 1000);
		printf(",\"duration_histogram\":");
		print_hist(e->duration_hist);
		printf("}");
		sep = ",";
	}
	printf("}");
}

static void print_sample(pid_t pid, const struct syscall_stats *s)
{
	printf("{\"timestamp\":%lld,\"pid\":%d", (long long)time(NULL), pid);
	printf(",\"syscall_count\":%llu", hist_count(s->duration_hist));
	printf(",\"syscall_errors\":%llu", (unsigned long long)s->errors);
	printf(",\"unmatched_exits\":%llu",
		   (unsigned long long)s->unmatched_exits);
	printf(",\"start_failures\":%llu",
		   (unsigned long long)s->start_failures);
	printf(",\"syscall_duration_histogram\":");
	print_hist(s->duration_hist);
	printf(",\"syscalls\":");
	print_by_syscall(s->by_syscall);
	printf("}\n");
	fflush(stdout);
}

int main(int argc, char **argv)
{
	struct syscall_stats prev = {0}, cur, delta;
	struct syscall_stats *percpu = NULL;
	struct observer_bpf *skel = NULL;
	int ret = 1;
	int ncpus;
	pid_t pid;
	int err;

	if (argc != 2 || parse_pid(argv[1], &pid)) {
		fprintf(stderr, "Usage: %s PID\n", argv[0]);
		return 1;
	}

	ncpus = libbpf_num_possible_cpus();
	if (ncpus <= 0) {
		fprintf(stderr, "Cannot determine CPU count: %s\n",
			strerror(-ncpus));
		return 1;
	}

	percpu = calloc(ncpus, sizeof(*percpu));
	if (!percpu) {
		perror("calloc");
		goto out;
	}

	skel = observer_bpf__open();
	if (!skel) {
		fprintf(stderr, "Failed to open BPF object\n");
		goto out;
	}
	skel->rodata->target_tgid = pid;

	err = observer_bpf__load(skel);
	if (!err)
		err = observer_bpf__attach(skel);
	if (err) {
		fprintf(stderr, "Failed to load/attach BPF programs: %s\n",
			strerror(-err));
		goto out;
	}

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	fprintf(stderr, "Watching PID %d; Ctrl-C to stop.\n", pid);

	while (!stopping) {
		sleep(SAMPLE_INTERVAL_SEC);
		if (stopping)
			break; /* don't emit a partial interval */

		err = read_totals(skel->maps.stats, percpu, ncpus, &cur);
		if (err) {
			fprintf(stderr, "Failed to read stats: %s\n",
				strerror(-err));
			goto out;
		}
		delta = cur;
		stats_sub(&delta, &prev);
		prev = cur;
		print_sample(pid, &delta);
	}
	ret = 0;

out:
	observer_bpf__destroy(skel);
	free(percpu);
	return ret;
}
