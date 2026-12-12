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
#include <linux/futex.h>
#include <linux/types.h>
#include <bpf/bpf.h>
#include <bpf/libbpf.h>

#include "observer.h"
#include "observer.skel.h"

#define SAMPLE_INTERVAL_SEC 1
#define NSEC_PER_SEC 1000000000ULL
#define NSEC_PER_MSEC 1000000.0

/* Indexed by syscall number; generated from the system headers. */
static const char *const slot_names[WAIT_SLOTS] = {
#include "syscall_names.inc"
	[SYSCALL_OTHER] = "other",
	[WAIT_NO_SYSCALL] = "no_syscall",
	[WAIT_STOPPED] = "stopped",
};

static const char *const futex_names[FUTEX_COMMANDS] = {
	[FUTEX_WAIT] = "FUTEX_WAIT",
	[FUTEX_WAKE] = "FUTEX_WAKE",
	[FUTEX_REQUEUE] = "FUTEX_REQUEUE",
	[FUTEX_CMP_REQUEUE] = "FUTEX_CMP_REQUEUE",
	[FUTEX_WAKE_OP] = "FUTEX_WAKE_OP",
	[FUTEX_LOCK_PI] = "FUTEX_LOCK_PI",
	[FUTEX_UNLOCK_PI] = "FUTEX_UNLOCK_PI",
	[FUTEX_TRYLOCK_PI] = "FUTEX_TRYLOCK_PI",
	[FUTEX_WAIT_BITSET] = "FUTEX_WAIT_BITSET",
	[FUTEX_WAKE_BITSET] = "FUTEX_WAKE_BITSET",
	[FUTEX_WAIT_REQUEUE_PI] = "FUTEX_WAIT_REQUEUE_PI",
	[FUTEX_CMP_REQUEUE_PI] = "FUTEX_CMP_REQUEUE_PI",
	[FUTEX_LOCK_PI2] = "FUTEX_LOCK_PI2",
};

/* The wait that has lasted the longest and has not ended yet. */
struct current_wait {
	__u32 tid; /* 0 if no thread is blocked */
	struct wait_reason reason;
	__u64 ns;
};

/* The oldest system call that has not returned yet. */
struct current_call {
	__u32 tid; /* 0 if no thread is in a system call */
	struct running_syscall info; /* with the time of the current state */
	__u64 age_ns;
};

struct waker_entry {
	struct waker_key key;
	struct waker_stats total;
	struct waker_stats delta; /* in the last interval */
};

struct waker_table {
	struct waker_entry entries[MAX_WAKERS];
	int count;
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
	int b, nr, op;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] += src->duration_hist[b];

	dst->errors += src->errors;
	dst->unmatched_exits += src->unmatched_exits;
	dst->start_failures += src->start_failures;

	for (nr = 0; nr < SYSCALL_SLOTS; nr++)
		entry_add(&dst->by_syscall[nr], &src->by_syscall[nr]);

	for (op = 0; op < FUTEX_SLOTS; op++)
		dst->futex_ops[op] += src->futex_ops[op];
}

static void stats_sub(struct syscall_stats *dst,
			  const struct syscall_stats *src)
{
	/* TODO 5: dst -= src, field by field (see stats_add()). */
	int b, nr, op;

	for (b = 0; b < SYSCALL_HIST_BUCKETS; b++)
		dst->duration_hist[b] -= src->duration_hist[b];

	dst->errors -= src->errors;
	dst->unmatched_exits -= src->unmatched_exits;
	dst->start_failures -= src->start_failures;

	for (nr = 0; nr < SYSCALL_SLOTS; nr++)
		entry_sub(&dst->by_syscall[nr], &src->by_syscall[nr]);

	for (op = 0; op < FUTEX_SLOTS; op++)
		dst->futex_ops[op] -= src->futex_ops[op];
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

/* 0 if they are in the wrong order: clocks of different CPUs differ by a few ns. */
static __u64 ns_between(__u64 start, __u64 end)
{
	return end > start ? end - start : 0;
}

static void time_add(struct time_stats *dst, const struct time_stats *src)
{
	int slot;

	dst->on_cpu_ns += src->on_cpu_ns;
	dst->context_switches += src->context_switches;
	dst->alive_ns += src->alive_ns;

	for (slot = 0; slot < WAIT_SLOTS; slot++) {
		dst->runnable_ns[slot] += src->runnable_ns[slot];
		dst->blocked_ns[slot] += src->blocked_ns[slot];
	}
}

static void time_sub(struct time_stats *dst, const struct time_stats *src)
{
	int slot;

	dst->on_cpu_ns -= src->on_cpu_ns;
	dst->context_switches -= src->context_switches;
	dst->alive_ns -= src->alive_ns;

	for (slot = 0; slot < WAIT_SLOTS; slot++) {
		dst->runnable_ns[slot] -= src->runnable_ns[slot];
		dst->blocked_ns[slot] -= src->blocked_ns[slot];
	}
}

/*
 * Read one thread and add its current state, which has not ended yet, to its
 * totals. Otherwise a long wait would be invisible until it ends. current_ns is
 * the duration of that state so far, and call is the system call it is in.
 */
static int read_thread(const struct observer_bpf *skel, __u32 tid,
		       struct thread_time *thread, __u64 *current_ns,
		       struct current_call *call)
{
	__u64 pid_tgid = (__u64)skel->bss->target_tgid << 32 | tid;
	const struct bpf_map *threads = skel->maps.threads;
	struct time_stats *times = &thread->times;
	struct running_syscall *info = &call->info;
	__u32 slot = WAIT_NO_SYSCALL;
	struct thread_time copy;
	__u64 now = now_ns();
	int call_err;
	int err;

	memset(call, 0, sizeof(*call));
	/*
	 * The kernel can change the entry while it is being copied, so read it
	 * until two copies are identical. The call is read between them, so it
	 * matches the state of the thread.
	 */
	err = bpf_map__lookup_elem(threads, &tid, sizeof(tid), thread,
				   sizeof(*thread), 0);
	while (!err) {
		call_err = bpf_map__lookup_elem(skel->maps.syscall_start,
						&pid_tgid, sizeof(pid_tgid),
						info, sizeof(*info), 0);
		err = bpf_map__lookup_elem(threads, &tid, sizeof(tid), &copy,
					   sizeof(copy), 0);
		if (err || !memcmp(&copy, thread, sizeof(copy)))
			break;
		*thread = copy;
	}
	if (err)
		return err;

	call->tid = call_err ? 0 : tid;
	if (call->tid)
		slot = info->call.slot;

	/* The state may have started after we read the clock. */
	*current_ns = ns_between(thread->since, now);

	if (thread->state == THREAD_ON_CPU) {
		times->on_cpu_ns += *current_ns;
	} else if (thread->state == THREAD_RUNNABLE) {
		times->runnable_ns[slot] += *current_ns;
		info->runnable_ns += *current_ns;
	} else if (thread->state == THREAD_BLOCKED) {
		times->blocked_ns[thread->wait.slot] += *current_ns;
		info->blocked_ns += *current_ns;
	}

	call->age_ns = ns_between(info->start, now);
	times->alive_ns = ns_between(thread->start,
				     thread->state == THREAD_EXITED ?
				     thread->since : now);
	return 0;
}

/*
 * Sum the times of all threads into total and find the longest current wait and
 * the oldest current call. Finished threads are moved from the map to exited.
 */
static int read_times(const struct observer_bpf *skel,
		      struct time_stats *exited, struct time_stats *total,
		      struct current_wait *wait, struct current_call *oldest)
{
	const struct bpf_map *map = skel->maps.threads;
	struct current_call call;
	struct thread_time thread;
	__u64 current_ns;
	__u32 tid, next;
	int key_err;
	int err;

	*total = *exited;
	memset(wait, 0, sizeof(*wait));
	memset(oldest, 0, sizeof(*oldest));

	key_err = bpf_map__get_next_key(map, NULL, &next, sizeof(next));
	while (!key_err) {
		tid = next;
		/* Before the delete: a missing key restarts the iteration. */
		key_err = bpf_map__get_next_key(map, &tid, &next, sizeof(next));

		err = read_thread(skel, tid, &thread, &current_ns, &call);
		if (err)
			return err;
		time_add(total, &thread.times);

		if (thread.state == THREAD_BLOCKED && current_ns > wait->ns) {
			wait->tid = tid;
			wait->reason = thread.wait;
			wait->ns = current_ns;
		}
		if (call.tid && call.age_ns > oldest->age_ns)
			*oldest = call;

		if (thread.state == THREAD_EXITED) {
			time_add(exited, &thread.times);
			err = bpf_map__delete_elem(map, &tid, sizeof(tid), 0);
			if (err)
				return err;
		}
	}

	return key_err == -ENOENT ? 0 : key_err;
}

static struct waker_entry *find_waker(struct waker_table *table,
				      const struct waker_key *key)
{
	struct waker_entry *entry;
	int i;

	for (i = 0; i < table->count; i++)
		if (!memcmp(&table->entries[i].key, key, sizeof(*key)))
			return &table->entries[i];

	/* The map has at most MAX_WAKERS keys and none is ever deleted. */
	entry = &table->entries[table->count++];
	memset(entry, 0, sizeof(*entry));
	entry->key = *key;
	return entry;
}

static int read_wakers(const struct bpf_map *map, struct waker_table *table)
{
	struct waker_key *prev = NULL;
	struct waker_entry *entry;
	struct waker_stats total;
	struct waker_key key;
	int err;

	while (!(err = bpf_map__get_next_key(map, prev, &key, sizeof(key)))) {
		prev = &key;
		err = bpf_map__lookup_elem(map, &key, sizeof(key), &total,
					   sizeof(total), 0);
		if (err)
			return err;

		entry = find_waker(table, &key);
		entry->delta.waits = total.waits - entry->total.waits;
		entry->delta.blocked_ns =
			total.blocked_ns - entry->total.blocked_ns;
		entry->total = total;
	}

	return err == -ENOENT ? 0 : err;
}

/*
 * Run a BPF iterator program for each thread of a process. The kernel looks the
 * PID up in our own PID namespace.
 */
static int for_each_thread(const struct bpf_program *prog, pid_t pid)
{
	union bpf_iter_link_info target = { .task.pid = pid };
	struct bpf_iter_attach_opts opts;
	struct bpf_link *link;
	char buf[64];
	ssize_t len;
	int fd;

	/* Not LIBBPF_OPTS: it may not clear the padding, which libbpf checks. */
	memset(&opts, 0, sizeof(opts));
	opts.sz = sizeof(opts);
	opts.link_info = &target;
	opts.link_info_len = sizeof(target);

	link = bpf_program__attach_iter(prog, &opts);
	if (!link)
		return -errno;

	fd = bpf_iter_create(bpf_link__fd(link));
	if (fd < 0) {
		bpf_link__destroy(link);
		return fd;
	}

	/* The program runs while we read; it does not output anything. */
	do {
		len = read(fd, buf, sizeof(buf));
	} while (len > 0 || (len < 0 && (errno == EINTR || errno == EAGAIN)));

	close(fd);
	bpf_link__destroy(link);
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

static __u64 sum_slots(const __u64 *ns)
{
	__u64 sum = 0;
	int slot;

	for (slot = 0; slot < WAIT_SLOTS; slot++)
		sum += ns[slot];

	return sum;
}

/* Print the slots that are not 0 as {"name":ms,...}. */
static void print_slots(const __u64 *ns)
{
	const char *sep = "";
	int slot;

	printf("{");
	for (slot = 0; slot < WAIT_SLOTS; slot++) {
		if (!ns[slot])
			continue;
		print_slot_name(sep, slot);
		printf("%.3f", ns[slot] / NSEC_PER_MSEC);
		sep = ",";
	}
	printf("}");
}

/*
 * Print where the time of this interval went. on_cpu_ms, runnable_delay_ms and
 * blocked_ms add up to alive_ms, the sum of the lifetimes of the threads. For
 * one thread that runs during the whole interval, this is also elapsed_ms.
 */
static void print_times(const struct time_stats *t, __u64 cpu_time_ns,
			__u64 elapsed_ns)
{
	__u64 runnable_ns = sum_slots(t->runnable_ns);
	__u64 blocked_ns = sum_slots(t->blocked_ns);

	printf(",\"elapsed_ms\":%.3f", elapsed_ns / NSEC_PER_MSEC);
	printf(",\"alive_ms\":%.3f", t->alive_ns / NSEC_PER_MSEC);
	printf(",\"cpu_time_ms\":%.3f", cpu_time_ns / NSEC_PER_MSEC);
	printf(",\"cpu_percent\":%.1f", 100.0 * t->on_cpu_ns / elapsed_ns);
	printf(",\"context_switches\":%llu",
	       (unsigned long long)t->context_switches);
	printf(",\"on_cpu_ms\":%.3f", t->on_cpu_ns / NSEC_PER_MSEC);
	printf(",\"off_cpu_time_ms\":%.3f",
	       (runnable_ns + blocked_ns) / NSEC_PER_MSEC);
	printf(",\"runnable_delay_ms\":%.3f", runnable_ns / NSEC_PER_MSEC);
	printf(",\"runnable_in_ms\":");
	print_slots(t->runnable_ns);
	printf(",\"blocked_ms\":%.3f", blocked_ns / NSEC_PER_MSEC);
	printf(",\"blocked_in_ms\":");
	print_slots(t->blocked_ns);
}

/* A process can have any name, even one that would break the JSON. */
static void print_comm(const char *comm)
{
	int i;

	for (i = 0; i < COMM_LEN && comm[i]; i++) {
		unsigned char c = comm[i];

		if (c == '"' || c == '\\')
			printf("\\%c", c);
		else
			putchar(c < 0x20 || c > 0x7e ? '?' : c);
	}
}

static void print_futex_name(int slot)
{
	int command = slot & (FUTEX_COMMANDS - 1);

	if (futex_names[command])
		printf("\"%s", futex_names[command]);
	else
		printf("\"FUTEX_%d", command);
	printf("%s\"", slot & FUTEX_SLOT_PRIVATE ? "_PRIVATE" : "");
}

static void print_current_wait(const struct current_wait *wait)
{
	if (!wait->tid) {
		printf(",\"current_wait\":null");
		return;
	}

	printf(",\"current_wait\":{\"tid\":%u,", wait->tid);
	print_slot_name("\"blocked_in_ms\":{", wait->reason.slot);
	printf("%.3f}", wait->ns / NSEC_PER_MSEC);
	if (wait->reason.slot == SYS_futex) {
		printf(",\"futex_op\":");
		print_futex_name(wait->reason.futex_slot);
	}
	printf("}");
}

static void print_current_call(const struct current_call *call)
{
	const struct running_syscall *info = &call->info;
	__u64 off_cpu_ns = info->blocked_ns + info->runnable_ns;

	if (!call->tid) {
		printf(",\"current_call\":null");
		return;
	}

	printf(",\"current_call\":{\"tid\":%u,", call->tid);
	print_slot_name("\"age_ms\":{", info->call.slot);
	printf("%.3f}", call->age_ns / NSEC_PER_MSEC);
	printf(",\"age_is_minimum\":%s", info->partial ? "true" : "false");
	printf(",\"on_cpu_ms\":%.3f",
	       ns_between(off_cpu_ns, call->age_ns) / NSEC_PER_MSEC);
	printf(",\"runnable_ms\":%.3f", info->runnable_ns / NSEC_PER_MSEC);
	printf(",\"blocked_ms\":%.3f}", info->blocked_ns / NSEC_PER_MSEC);
}

/* Print who ended the waits that ended in this interval. */
static void print_wakers(const struct waker_table *table)
{
	const char *sep = "";
	int i;

	printf(",\"woken_by\":[");
	for (i = 0; i < table->count; i++) {
		const struct waker_entry *e = &table->entries[i];

		if (!e->delta.waits)
			continue;

		printf("%s{\"waker\":\"", sep);
		if (e->key.waker.context == WAKER_INTERRUPT)
			printf("interrupt");
		else
			print_comm(e->key.waker.comm);
		if (e->key.waker.context == WAKER_SOFTIRQ)
			printf(" (softirq)");
		printf("\",\"waits\":%llu,",
		       (unsigned long long)e->delta.waits);
		print_slot_name("\"blocked_in_ms\":{", e->key.slot);
		printf("%.3f}}", e->delta.blocked_ns / NSEC_PER_MSEC);
		sep = ",";
	}
	printf("]");
}

static void print_futex_ops(const __u64 *ops)
{
	const char *sep = "";
	int slot;

	printf(",\"futex_ops\":{");
	for (slot = 0; slot < FUTEX_SLOTS; slot++) {
		if (!ops[slot])
			continue;
		printf("%s", sep);
		print_futex_name(slot);
		printf(":%llu", (unsigned long long)ops[slot]);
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
	print_futex_ops(s->futex_ops);
}

int main(int argc, char **argv)
{
	struct time_stats prev_times = {0}, exited_times = {0};
	struct time_stats times, time_delta;
	struct waker_table wakers = {0};
	struct current_wait wait;
	struct current_call call;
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
	skel->rodata->futex_nr = SYS_futex;
	/* for_each_thread() runs these two. */
	bpf_program__set_autoattach(skel->progs.find_target, false);
	bpf_program__set_autoattach(skel->progs.scan_threads, false);

	err = observer_bpf__load(skel);
	if (!err)
		err = observer_bpf__attach(skel);
	if (err) {
		fprintf(stderr, "Failed to load/attach BPF programs: %s\n",
			strerror(-err));
		goto out;
	}

	prev_ns = now_ns();
	err = for_each_thread(skel->progs.find_target, pid);
	if (!err)
		err = for_each_thread(skel->progs.scan_threads, pid);
	if (err) {
		fprintf(stderr, "Failed to find the existing threads: %s\n",
			strerror(-err));
		goto out;
	}
	if (!skel->bss->target_tgid) {
		fprintf(stderr, "There is no process with PID %d\n", pid);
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
		err = read_times(skel, &exited_times, &times, &wait, &call);
		if (err) {
			fprintf(stderr, "Failed to read thread times: %s\n",
				strerror(-err));
			goto out;
		}
		time_delta = times;
		time_sub(&time_delta, &prev_times);
		prev_times = times;

		err = read_wakers(skel->maps.wakers, &wakers);
		if (err) {
			fprintf(stderr, "Failed to read the wakers: %s\n",
				strerror(-err));
			goto out;
		}

		if (skel->bss->map_full && !warned) {
			fprintf(stderr, "Map full: times or wakers missing\n");
			warned = true;
		}

		printf("{\"timestamp\":%lld,\"pid\":%d",
		       (long long)time(NULL), pid);
		print_times(&time_delta, times.on_cpu_ns, sample_ns - prev_ns);
		print_current_wait(&wait);
		print_current_call(&call);
		print_wakers(&wakers);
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
