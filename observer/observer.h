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

/*
 * Slots for the futex operations: the command (FUTEX_WAIT, FUTEX_WAKE, ...),
 * plus FUTEX_SLOT_PRIVATE if the call has FUTEX_PRIVATE_FLAG.
 */
#define FUTEX_COMMANDS 16
#define FUTEX_SLOT_PRIVATE FUTEX_COMMANDS
#define FUTEX_SLOTS (2 * FUTEX_COMMANDS)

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
	/* Completed futex calls, split by operation. */
	__u64 futex_ops[FUTEX_SLOTS];
};

/*
 * Where a thread can be when it waits: in a system call (same slots as above),
 * or one of these two.
 */
#define WAIT_NO_SYSCALL SYSCALL_SLOTS
#define WAIT_STOPPED (SYSCALL_SLOTS + 1)
#define WAIT_SLOTS (SYSCALL_SLOTS + 2)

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
	__u64 runnable_ns[WAIT_SLOTS];
	__u64 blocked_ns[WAIT_SLOTS];
	__u64 context_switches;
	/* Computed by main.c from the start and the end of the thread. */
	__u64 alive_ns;
};

/* What a thread is blocked in. */
struct wait_reason {
	__u32 slot; /* one of WAIT_SLOTS */
	__u32 futex_slot; /* only for the futex call */
};

/* The system call a thread is in. */
struct running_syscall {
	__u64 start; /* entry time, ns */
	/* Parts that have ended. The rest of the call was spent on a CPU. */
	__u64 blocked_ns;
	__u64 runnable_ns;
	/* 1 if it began before the observer; start is when we found it. */
	__u64 partial;
	struct wait_reason call;
};

#define COMM_LEN 16

enum waker_context {
	WAKER_PROCESS,
	/*
	 * The kernel did the work while this process was running. Usually the
	 * process asked for it (TCP on the same machine), but not always.
	 */
	WAKER_SOFTIRQ,
	/* A device or a timer; the process that was running is unrelated. */
	WAKER_INTERRUPT,
};

struct waker {
	__u32 context; /* enum waker_context */
	char comm[COMM_LEN]; /* empty for WAKER_INTERRUPT */
};

struct thread_time {
	__u64 start; /* when we first saw the thread, ns */
	__u64 since; /* when the current state began, ns */
	__u32 state; /* enum thread_state */
	struct wait_reason wait; /* of the current or last wait */
	struct waker waker; /* the last one */
	struct time_stats times;
};

/* Who ended the waits, and what the thread was blocked in. */
#define MAX_WAKERS 256

struct waker_key {
	__u32 slot;
	struct waker waker;
};

struct waker_stats {
	__u64 waits;
	__u64 blocked_ns;
};

#endif /* OBSERVER_H */
