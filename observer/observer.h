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

#endif /* OBSERVER_H */
