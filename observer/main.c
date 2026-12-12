#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <linux/types.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>

#include "observer.h"
#include "observer.skel.h"

#define SAMPLE_INTERVAL_SEC 1
#define NSEC_PER_SEC 1000000000ULL
#define NSEC_PER_MSEC 1000000.0

/* Indexed by syscall number; generated from the system headers. */
static const char *const slot_names[BLOCKED_SLOTS] = {
#include "syscall_names.inc"
	[SYSCALL_OTHER] = "other",
	[BLOCKED_NO_SYSCALL] = "no_syscall",
	[BLOCKED_STOPPED] = "stopped",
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

/* The same clock as bpf_ktime_get_ns(). */
static __u64 now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * NSEC_PER_SEC + ts.tv_nsec;
}

static void time_add(struct time_stats *dst, const struct time_stats *src)
{
	int slot;

	dst->on_cpu_ns += src->on_cpu_ns;
	dst->runnable_ns += src->runnable_ns;
	dst->context_switches += src->context_switches;

	for (slot = 0; slot < BLOCKED_SLOTS; slot++)
		dst->blocked_ns[slot] += src->blocked_ns[slot];
}

static void time_sub(struct time_stats *dst, const struct time_stats *src)
{
	int slot;

	dst->on_cpu_ns -= src->on_cpu_ns;
	dst->runnable_ns -= src->runnable_ns;
	dst->context_switches -= src->context_switches;

	for (slot = 0; slot < BLOCKED_SLOTS; slot++)
		dst->blocked_ns[slot] -= src->blocked_ns[slot];
}

/*
 * Read one thread and add its current state, which has not ended yet, to its
 * totals. Otherwise a long wait would be invisible until it ends.
 */
static int read_thread(const struct bpf_map *map, __u32 tid,
		       struct thread_time *thread)
{
	struct time_stats *times = &thread->times;
	struct thread_time copy;
	__u64 now = now_ns();
	__u64 elapsed;
	int err;

	/*
	 * The kernel can change the entry while it is being copied, so read it
	 * until two copies are identical.
	 */
	err = bpf_map__lookup_elem(map, &tid, sizeof(tid), thread,
				   sizeof(*thread), 0);
	while (!err) {
		err = bpf_map__lookup_elem(map, &tid, sizeof(tid), &copy,
					   sizeof(copy), 0);
		if (err || !memcmp(&copy, thread, sizeof(copy)))
			break;
		*thread = copy;
	}
	if (err)
		return err;

	/* The state may have started after we read the clock. */
	if (now <= thread->since)
		return 0;
	elapsed = now - thread->since;

	if (thread->state == THREAD_ON_CPU)
		times->on_cpu_ns += elapsed;
	else if (thread->state == THREAD_RUNNABLE)
		times->runnable_ns += elapsed;
	else if (thread->state == THREAD_BLOCKED)
		times->blocked_ns[thread->blocked_slot] += elapsed;

	return 0;
}

/*
 * Sum the times of all threads into total. Finished threads are moved from the
 * map to exited.
 */
static int read_times(const struct bpf_map *map, struct time_stats *exited,
		      struct time_stats *total)
{
	struct thread_time thread;
	__u32 tid, next;
	int key_err;
	int err;

	*total = *exited;

	key_err = bpf_map__get_next_key(map, NULL, &next, sizeof(next));
	while (!key_err) {
		tid = next;
		/* Before the delete: a missing key restarts the iteration. */
		key_err = bpf_map__get_next_key(map, &tid, &next, sizeof(next));

		err = read_thread(map, tid, &thread);
		if (err)
			return err;
		time_add(total, &thread.times);

		if (thread.state == THREAD_EXITED) {
			time_add(exited, &thread.times);
			err = bpf_map__delete_elem(map, &tid, sizeof(tid), 0);
			if (err)
				return err;
		}
	}

	return key_err == -ENOENT ? 0 : key_err;
}

/* Run the scan_threads BPF program, which adds the existing threads. */
static int scan_threads(const struct bpf_link *link)
{
	char buf[64];
	ssize_t len;
	int fd;

	fd = bpf_iter_create(bpf_link__fd(link));
	if (fd < 0)
		return fd;

	/* The program runs while we read; it does not output anything. */
	do {
		len = read(fd, buf, sizeof(buf));
	} while (len > 0 || (len < 0 && (errno == EINTR || errno == EAGAIN)));

	close(fd);
	return len < 0 ? -EIO : 0;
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

/* Print the name of a slot as a JSON key, after a separator. */
static void print_slot_name(const char *sep, int slot)
{
	/* The kernel may be newer than the headers we built with. */
	if (slot_names[slot])
		printf("%s\"%s\":", sep, slot_names[slot]);
	else
		printf("%s\"syscall_%d\":", sep, slot);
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

		print_slot_name(sep, nr);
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

/*
 * Print where the time of this interval went. For one thread, on_cpu_ms,
 * runnable_delay_ms and blocked_ms add up to elapsed_ms.
 */
static void print_times(const struct time_stats *t, __u64 cpu_time_ns,
			__u64 elapsed_ns)
{
	const char *sep = "";
	__u64 blocked_ns = 0;
	int slot;

	for (slot = 0; slot < BLOCKED_SLOTS; slot++)
		blocked_ns += t->blocked_ns[slot];

	printf(",\"elapsed_ms\":%.3f", elapsed_ns / NSEC_PER_MSEC);
	printf(",\"cpu_time_ms\":%.3f", cpu_time_ns / NSEC_PER_MSEC);
	printf(",\"cpu_percent\":%.1f", 100.0 * t->on_cpu_ns / elapsed_ns);
	printf(",\"context_switches\":%llu",
	       (unsigned long long)t->context_switches);
	printf(",\"on_cpu_ms\":%.3f", t->on_cpu_ns / NSEC_PER_MSEC);
	printf(",\"off_cpu_time_ms\":%.3f",
	       (t->runnable_ns + blocked_ns) / NSEC_PER_MSEC);
	printf(",\"runnable_delay_ms\":%.3f", t->runnable_ns / NSEC_PER_MSEC);
	printf(",\"blocked_ms\":%.3f", blocked_ns / NSEC_PER_MSEC);

	printf(",\"blocked_in_ms\":{");
	for (slot = 0; slot < BLOCKED_SLOTS; slot++) {
		if (!t->blocked_ns[slot])
			continue;
		print_slot_name(sep, slot);
		printf("%.3f", t->blocked_ns[slot] / NSEC_PER_MSEC);
		sep = ",";
	}
	printf("}");
}

static void print_syscalls(const struct syscall_stats *s)
{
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
}

int main(int argc, char **argv)
{
	struct time_stats prev_times = {0}, exited_times = {0};
	struct time_stats times, time_delta;
	struct syscall_stats prev = {0}, cur, delta;
	struct syscall_stats *percpu = NULL;
	struct observer_bpf *skel = NULL;
	__u64 prev_ns, sample_ns;
	bool warned = false;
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

	prev_ns = now_ns();
	err = scan_threads(skel->links.scan_threads);
	if (err) {
		fprintf(stderr, "Failed to find the existing threads: %s\n",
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

		sample_ns = now_ns();
		err = read_times(skel->maps.threads, &exited_times, &times);
		if (err) {
			fprintf(stderr, "Failed to read thread times: %s\n",
				strerror(-err));
			goto out;
		}
		time_delta = times;
		time_sub(&time_delta, &prev_times);
		prev_times = times;

		if (skel->bss->threads_full && !warned) {
			fprintf(stderr, "Too many threads: times incomplete\n");
			warned = true;
		}

		printf("{\"timestamp\":%lld,\"pid\":%d",
		       (long long)time(NULL), pid);
		print_times(&time_delta, times.on_cpu_ns, sample_ns - prev_ns);
		print_syscalls(&delta);
		printf("}\n");
		fflush(stdout);
		prev_ns = sample_ns;
	}
	ret = 0;

out:
	observer_bpf__destroy(skel);
	free(percpu);
	return ret;
}
