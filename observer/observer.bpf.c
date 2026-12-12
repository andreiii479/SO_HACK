#include "vmlinux.h"
#include <bpf/bpf_helpers.h>
#include <bpf/bpf_core_read.h>
#include <bpf/bpf_tracing.h>
#include "observer.h"

#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC 1000000ULL

/* Task states from include/linux/sched.h; macros are not part of vmlinux.h. */
#define TASK_RUNNING 0x0
#define __TASK_STOPPED 0x4
#define __TASK_TRACED 0x8

#define MAX_THREADS 1024

_Static_assert((SYSCALL_SLOTS & (SYSCALL_SLOTS - 1)) == 0,
	       "syscall_slot() needs a power of two");

char LICENSE[] SEC("license") = "Dual BSD/GPL";

const volatile __u32 target_tgid;

struct running_syscall {
	__u64 start; /* entry time, ns */
	__u32 slot;
};

/* The system call each thread is in */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, 16384);
	__type(key, __u64); /* pid_tgid */
	__type(value, struct running_syscall);
} syscall_start SEC(".maps");

struct {
	__uint(type, BPF_MAP_TYPE_PERCPU_ARRAY);
	__uint(max_entries, 1);
	__type(key, __u32);
	__type(value, struct syscall_stats);
} stats SEC(".maps");

/*
 * Time accounting per thread. The scheduler events of one thread never overlap,
 * so its entry needs no lock. main.c removes the entries of finished threads.
 */
struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, MAX_THREADS);
	__type(key, __u32); /* thread ID */
	__type(value, struct thread_time);
} threads SEC(".maps");

/* Set if a thread did not fit in the map above. */
bool threads_full;

/* Too large for the BPF stack (512 bytes). */
const struct thread_time new_thread = {};
static struct thread_time found_thread;

static __always_inline bool is_target(__u64 pid_tgid)
{
	return (pid_tgid >> 32) == target_tgid;
}

static __always_inline struct syscall_stats *this_cpu_stats(void)
{
	__u32 zero = 0;

	return bpf_map_lookup_elem(&stats, &zero);
}

static __always_inline __u32 duration_bucket(__u64 ns)
{
	/* TODO 1: Map ns to a bucket: <10us, <100us, <1ms, <10ms, >=10ms. */
	if (ns < 10 * NSEC_PER_USEC)
		return 0;
	if (ns < 100 * NSEC_PER_USEC)
		return 1;
	if (ns < NSEC_PER_MSEC)
		return 2;
	if (ns < 10 * NSEC_PER_MSEC)
		return 3;
	return 4;
}

static __always_inline __u32 syscall_slot(__u64 id)
{
	/* Invalid (negative) numbers also end up here, as huge unsigned ones. */
	if (id >= SYSCALL_OTHER)
		id = SYSCALL_OTHER;
	/*
	 * This mask changes nothing, but some compilers turn the check above into
	 * code that the verifier cannot follow, and it rejects the program. It is
	 * written in assembly because clang would remove it as unnecessary.
	 */
	asm volatile("%0 &= %1" : "+r"(id) : "i"(SYSCALL_SLOTS - 1));
	return id;
}

static __always_inline struct thread_time *get_thread(__u32 tid)
{
	struct thread_time *thread = bpf_map_lookup_elem(&threads, &tid);

	if (thread)
		return thread;

	bpf_map_update_elem(&threads, &tid, &new_thread, BPF_NOEXIST);
	thread = bpf_map_lookup_elem(&threads, &tid);
	if (!thread)
		threads_full = true;
	return thread;
}

/* Add the time spent in the current state to its total, then change it. */
static __always_inline void change_state(struct thread_time *thread,
					 enum thread_state state, __u32 slot,
					 __u64 now)
{
	struct time_stats *times = &thread->times;
	__u32 old_slot = thread->blocked_slot;
	__u64 elapsed = 0;

	/* Clocks of different CPUs can be a few ns apart. */
	if (now > thread->since)
		elapsed = now - thread->since;

	if (thread->state == THREAD_ON_CPU)
		times->on_cpu_ns += elapsed;
	else if (thread->state == THREAD_RUNNABLE)
		times->runnable_ns += elapsed;
	else if (thread->state == THREAD_BLOCKED && old_slot < BLOCKED_SLOTS)
		times->blocked_ns[old_slot] += elapsed;

	thread->since = now;
	thread->blocked_slot = slot;
	thread->state = state;
}

/* What a thread that has just stopped running is waiting in. */
static __always_inline __u32 blocked_slot(struct task_struct *task,
					  unsigned int task_state)
{
	__u64 pid_tgid = (__u64)task->tgid << 32 | task->pid;
	struct running_syscall *call;

	if (task_state & (__TASK_STOPPED | __TASK_TRACED))
		return BLOCKED_STOPPED;

	call = bpf_map_lookup_elem(&syscall_start, &pid_tgid);
	return call ? call->slot : BLOCKED_NO_SYSCALL;
}

SEC("tracepoint/raw_syscalls/sys_enter")
int on_sys_enter(struct trace_event_raw_sys_enter *ctx)
{
	/*
	 * TODO 2: If the current thread belongs to target_tgid, store the
	 * entry timestamp (bpf_ktime_get_ns()) in syscall_start, keyed by
	 * pid_tgid. Increment start_failures if the update fails.
	 */
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	struct running_syscall call = {};
	struct syscall_stats *s;

	if (!is_target(pid_tgid))
		return 0;

	call.start = bpf_ktime_get_ns();
	call.slot = syscall_slot(ctx->id);
	if (bpf_map_update_elem(&syscall_start, &pid_tgid, &call, BPF_ANY)) {
		s = this_cpu_stats();
		if (s)
			s->start_failures++;
	}

	return 0;
}

SEC("tracepoint/raw_syscalls/sys_exit")
int on_sys_exit(struct trace_event_raw_sys_exit *ctx)
{
	/*
	 * TODO 3: For target threads:
	 *  - look up the entry timestamp; if missing, increment unmatched_exits
	 *  - compute the duration, delete the entry from syscall_start
	 *  - increment the matching duration_hist bucket
	 *  - increment errors if ctx->ret < 0
	 */
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	struct running_syscall *call;
	struct syscall_entry *entry;
	struct syscall_stats *s;
	__u64 duration;
	__u32 bucket;

	if (!is_target(pid_tgid))
		return 0;

	s = this_cpu_stats();
	if (!s)
		return 0;

	if (ctx->ret < 0)
		s->errors++;

	call = bpf_map_lookup_elem(&syscall_start, &pid_tgid);
	if (!call) {
		s->unmatched_exits++;
		return 0;
	}

	duration = bpf_ktime_get_ns() - call->start;
	bpf_map_delete_elem(&syscall_start, &pid_tgid);

	bucket = duration_bucket(duration);
	entry = &s->by_syscall[syscall_slot(ctx->id)];

	s->duration_hist[bucket]++;
	entry->duration_hist[bucket]++;
	entry->total_ns += duration;
	if (ctx->ret < 0)
		entry->errors++;

	return 0;
}

SEC("tracepoint/sched/sched_process_exit")
int on_thread_exit(void *ctx)
{
	/* TODO 4: Remove the exiting target thread's entry from syscall_start. */
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	struct thread_time *thread;
	__u32 tid = pid_tgid;

	if (!is_target(pid_tgid))
		return 0;

	bpf_map_delete_elem(&syscall_start, &pid_tgid);

	thread = bpf_map_lookup_elem(&threads, &tid);
	if (thread)
		change_state(thread, THREAD_EXITED, 0, bpf_ktime_get_ns());

	return 0;
}

/* A CPU stops running prev and starts running next. */
SEC("tp_btf/sched_switch")
int BPF_PROG(on_sched_switch, bool preempt, struct task_struct *prev,
	     struct task_struct *next, unsigned int prev_state)
{
	bool from_target = prev->tgid == target_tgid;
	bool to_target = next->tgid == target_tgid;
	struct thread_time *thread;
	__u64 now;

	if (!from_target && !to_target)
		return 0;

	now = bpf_ktime_get_ns();

	if (from_target) {
		thread = get_thread(prev->pid);
		if (thread && thread->state != THREAD_EXITED) {
			thread->times.context_switches++;
			/* A preempted thread is ready, whatever its state. */
			if (preempt || prev_state == TASK_RUNNING)
				change_state(thread, THREAD_RUNNABLE, 0, now);
			else
				change_state(thread, THREAD_BLOCKED,
					     blocked_slot(prev, prev_state),
					     now);
		}
	}

	if (to_target) {
		thread = get_thread(next->pid);
		if (thread && thread->state != THREAD_EXITED)
			change_state(thread, THREAD_ON_CPU, 0, now);
	}

	return 0;
}

SEC("tp_btf/sched_wakeup")
int BPF_PROG(on_sched_wakeup, struct task_struct *task)
{
	struct thread_time *thread;
	__u32 tid = task->pid;

	if (task->tgid != target_tgid)
		return 0;

	/* A thread can also be woken before it had time to stop running. */
	thread = bpf_map_lookup_elem(&threads, &tid);
	if (thread && thread->state == THREAD_BLOCKED)
		change_state(thread, THREAD_RUNNABLE, 0, bpf_ktime_get_ns());

	return 0;
}

SEC("tp_btf/sched_wakeup_new")
int BPF_PROG(on_sched_wakeup_new, struct task_struct *task)
{
	struct thread_time *thread;

	if (task->tgid != target_tgid)
		return 0;

	thread = get_thread(task->pid);
	if (thread && thread->state == THREAD_NEW)
		change_state(thread, THREAD_RUNNABLE, 0, bpf_ktime_get_ns());

	return 0;
}

/* The saved system call number has a different name on each architecture. */
struct pt_regs___x86 {
	unsigned long orig_ax;
} __attribute__((preserve_access_index));

struct pt_regs___arm64 {
	int syscallno;
} __attribute__((preserve_access_index));

static __always_inline __u32 saved_syscall_slot(struct task_struct *task)
{
	void *regs = (void *)bpf_task_pt_regs(task);
	struct pt_regs___arm64 *arm64 = regs;
	struct pt_regs___x86 *x86 = regs;
	__s64 id = -1;

	if (bpf_core_field_exists(x86->orig_ax))
		id = BPF_CORE_READ(x86, orig_ax);
	else if (bpf_core_field_exists(arm64->syscallno))
		id = BPF_CORE_READ(arm64, syscallno);

	return id < 0 ? BLOCKED_NO_SYSCALL : syscall_slot(id);
}

/*
 * Find the state of the threads that already exist. main.c runs this once,
 * after the other programs are attached. Without it, a thread that never
 * changes its state (blocked forever, or alone on a CPU) would not be seen.
 */
SEC("iter/task")
int scan_threads(struct bpf_iter__task *ctx)
{
	struct task_struct *task = ctx->task;
	__u32 task_state;
	__u32 tid;

	if (!task || task->tgid != target_tgid || task->exit_state)
		return 0;

	tid = task->pid;
	task_state = task->__state;
	found_thread.blocked_slot = 0;

	if (task->on_cpu) {
		found_thread.state = THREAD_ON_CPU;
	} else if (task_state == TASK_RUNNING) {
		found_thread.state = THREAD_RUNNABLE;
	} else {
		found_thread.state = THREAD_BLOCKED;
		if (task_state & (__TASK_STOPPED | __TASK_TRACED))
			found_thread.blocked_slot = BLOCKED_STOPPED;
		else
			found_thread.blocked_slot = saved_syscall_slot(task);
	}

	/* If a scheduler event already added the thread, it knows better. */
	found_thread.since = bpf_ktime_get_ns();
	bpf_map_update_elem(&threads, &tid, &found_thread, BPF_NOEXIST);

	return 0;
}
