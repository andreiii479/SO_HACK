/* Types shared by observer.bpf.c and main.c. */
#ifndef OBSERVER_H
#define OBSERVER_H

/* <10us, <100us, <1ms, <10ms, >=10ms */
#define SYSCALL_HIST_BUCKETS 5

/*
 * Slots in the per-syscall breakdown, indexed by syscall number. The last one
 * collects every number that does not fit, so no call is lost.
 */
#define SYSCALL_SLOTS 512
#define SYSCALL_OTHER (SYSCALL_SLOTS - 1)

/* Completed calls of a single syscall. */
struct syscall_entry {
	__u64 duration_hist[SYSCALL_HIST_BUCKETS];
	__u64 total_ns;
	__u64 errors;
};

/* Per-CPU map values are limited to 32 KiB; this one takes about 28 KiB. */
struct syscall_stats {
	/* Completed syscalls, bucketed by duration. */
	__u64 duration_hist[SYSCALL_HIST_BUCKETS];
	/* Negative return values. */
	__u64 errors;
	/* Exits without a recorded entry. */
	__u64 unmatched_exits;
	/* Entry timestamps that could not be stored. */
	__u64 start_failures;
	/* The same completed syscalls, split by syscall number. */
	struct syscall_entry by_syscall[SYSCALL_SLOTS];
};

/*
 * What a thread can be blocked in: a system call (same slots as above), or one
 * of these two.
 */
#define BLOCKED_NO_SYSCALL SYSCALL_SLOTS
#define BLOCKED_STOPPED (SYSCALL_SLOTS + 1)
#define BLOCKED_SLOTS (SYSCALL_SLOTS + 2)

enum thread_state {
	THREAD_NEW, /* nothing known yet */
	THREAD_ON_CPU,
	THREAD_RUNNABLE, /* ready, but waiting for a CPU */
	THREAD_BLOCKED,
	THREAD_EXITED,
};

/* Where the time went. Only states that have ended are included. */
struct time_stats {
	__u64 on_cpu_ns;
	__u64 runnable_ns;
	__u64 blocked_ns[BLOCKED_SLOTS];
	__u64 context_switches;
};

struct thread_time {
	__u32 state; /* enum thread_state */
	__u32 blocked_slot; /* only for THREAD_BLOCKED */
	__u64 since; /* when the current state began, ns */
	struct time_stats times;
};

#endif /* OBSERVER_H */
