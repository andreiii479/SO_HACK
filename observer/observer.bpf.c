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

/* Bits of the preemption counter, from include/linux/preempt.h. */
#define SERVING_SOFTIRQ 0x100
#define HARDIRQ_OR_NMI 0xff0000

/* From include/uapi/linux/futex.h. */
#define FUTEX_PRIVATE_FLAG 128

#define MAX_THREADS 1024

_Static_assert((SYSCALL_SLOTS & (SYSCALL_SLOTS - 1)) == 0,
	       "syscall_slot() needs a power of two");

char LICENSE[] SEC("license") = "Dual BSD/GPL";

/*
 * The observed process, as the kernel numbers it. The PID on the command line
 * can be different (in a container or in WSL), so find_target looks it up. Until
 * then it is 0, and the other programs do nothing.
 */
__u32 target_tgid;
/* The number of the futex call; it depends on the architecture. */
const volatile __u32 futex_nr;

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

struct {
	__uint(type, BPF_MAP_TYPE_HASH);
	__uint(max_entries, MAX_WAKERS);
	__type(key, struct waker_key);
	__type(value, struct waker_stats);
} wakers SEC(".maps");

/* Set if something did not fit in the two maps above. */
bool map_full;

/* Too large for the BPF stack (512 bytes). */
const struct thread_time new_thread = {};
static struct thread_time found_thread;

static __always_inline bool is_target(__u32 tgid)
{
	/* 0 is also the number of the idle tasks. */
	return target_tgid && tgid == target_tgid;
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

static __always_inline struct wait_reason describe_call(__u64 id, __u64 arg2)
{
	struct wait_reason call = { .slot = syscall_slot(id) };

	/* futex(address, operation, ...) */
	if (call.slot == futex_nr) {
		call.futex_slot = arg2 & (FUTEX_COMMANDS - 1);
		if (arg2 & FUTEX_PRIVATE_FLAG)
			call.futex_slot += FUTEX_SLOT_PRIVATE;
	}
	return call;
}

static __always_inline struct thread_time *get_thread(__u32 tid)
{
	struct thread_time *thread = bpf_map_lookup_elem(&threads, &tid);

	if (thread)
		return thread;

	bpf_map_update_elem(&threads, &tid, &new_thread, BPF_NOEXIST);
	thread = bpf_map_lookup_elem(&threads, &tid);
	if (!thread)
		map_full = true;
	return thread;
}

/* The system call that a thread of the target is in, or NULL. */
static __always_inline struct running_syscall *get_call(__u32 tid)
{
	__u64 pid_tgid = (__u64)target_tgid << 32 | tid;

	return bpf_map_lookup_elem(&syscall_start, &pid_tgid);
}

/*
 * Add the time spent in the current state to the totals of the thread and of its
 * system call, then change the state.
 */
static __always_inline void change_state(struct thread_time *thread, __u32 tid,
					 enum thread_state state, __u64 now)
{
	struct time_stats *times = &thread->times;
	struct running_syscall *running;
	__u64 elapsed = 0;
	__u32 slot;

	/* Clocks of different CPUs can be a few ns apart. */
	if (now > thread->since)
		elapsed = now - thread->since;

	if (thread->state == THREAD_NEW) {
		thread->start = now;
	} else if (thread->state == THREAD_ON_CPU) {
		times->on_cpu_ns += elapsed;
	} else if (thread->state == THREAD_RUNNABLE) {
		running = get_call(tid);
		slot = running ? running->call.slot : WAIT_NO_SYSCALL;
		if (slot < WAIT_SLOTS)
			times->runnable_ns[slot] += elapsed;
		if (running)
			running->runnable_ns += elapsed;
	} else if (thread->state == THREAD_BLOCKED) {
		running = get_call(tid);
		slot = thread->wait.slot;
		if (slot < WAIT_SLOTS)
			times->blocked_ns[slot] += elapsed;
		if (running)
			running->blocked_ns += elapsed;
	}

	thread->since = now;
	thread->state = state;
}

/* What a thread that has just stopped running is waiting in. */
static __always_inline struct wait_reason wait_reason(__u32 tid,
						      unsigned int task_state)
{
	struct wait_reason reason = { .slot = WAIT_NO_SYSCALL };
	struct running_syscall *running;

	if (task_state & (__TASK_STOPPED | __TASK_TRACED)) {
		reason.slot = WAIT_STOPPED;
		return reason;
	}

	running = get_call(tid);
	if (running)
		reason = running->call;
	return reason;
}

/* The preemption counter moved in Linux 6.15, and is per thread on ARM. */
extern const int __preempt_count __ksym __weak;

struct pcpu_hot___old {
	int preempt_count;
} __attribute__((preserve_access_index));

extern const struct pcpu_hot___old pcpu_hot __ksym __weak;

struct thread_info___arm64 {
	__u64 preempt_count;
} __attribute__((preserve_access_index));

static __always_inline enum waker_context current_context(void)
{
	struct thread_info___arm64 *info = (void *)bpf_get_current_task_btf();
	const struct pcpu_hot___old *hot;
	__u32 count = 0;

	if (&__preempt_count) {
		count = *(const int *)bpf_this_cpu_ptr(&__preempt_count);
	} else if (&pcpu_hot) {
		hot = bpf_this_cpu_ptr(&pcpu_hot);
		count = hot->preempt_count;
	} else if (bpf_core_field_exists(info->preempt_count)) {
		count = BPF_CORE_READ(info, preempt_count);
	}

	if (count & HARDIRQ_OR_NMI)
		return WAKER_INTERRUPT;
	if (count & SERVING_SOFTIRQ)
		return WAKER_SOFTIRQ;
	return WAKER_PROCESS;
}

/* Count a wait that has just ended. */
static __always_inline void count_wait(const struct thread_time *thread,
				       __u64 now)
{
	struct waker_key key = { .slot = thread->wait.slot };
	const struct waker_stats zero = {};
	struct waker_stats *stats;

	key.waker = thread->waker;
	bpf_map_update_elem(&wakers, &key, &zero, BPF_NOEXIST);
	stats = bpf_map_lookup_elem(&wakers, &key);
	if (!stats) {
		map_full = true;
		return;
	}

	__sync_fetch_and_add(&stats->waits, 1);
	if (now > thread->since)
		__sync_fetch_and_add(&stats->blocked_ns, now - thread->since);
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
	struct running_syscall running = {};
	struct syscall_stats *s;

	if (!is_target(pid_tgid >> 32))
		return 0;

	running.call = describe_call(ctx->id, ctx->args[1]);
	running.start = bpf_ktime_get_ns();
	if (bpf_map_update_elem(&syscall_start, &pid_tgid, &running, BPF_ANY)) {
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
	struct running_syscall *running;
	struct syscall_entry *entry;
	struct syscall_stats *s;
	__u32 futex_slot;
	__u64 duration;
	__u32 bucket;
	__u32 slot;

	if (!is_target(pid_tgid >> 32))
		return 0;

	s = this_cpu_stats();
	if (!s)
		return 0;

	if (ctx->ret < 0)
		s->errors++;

	/* Without the real entry time, there is no duration either. */
	running = bpf_map_lookup_elem(&syscall_start, &pid_tgid);
	if (!running || running->partial) {
		s->unmatched_exits++;
		bpf_map_delete_elem(&syscall_start, &pid_tgid);
		return 0;
	}

	duration = bpf_ktime_get_ns() - running->start;
	futex_slot = running->call.futex_slot & (FUTEX_SLOTS - 1);
	bpf_map_delete_elem(&syscall_start, &pid_tgid);

	bucket = duration_bucket(duration);
	slot = syscall_slot(ctx->id);
	entry = &s->by_syscall[slot];

	s->duration_hist[bucket]++;
	entry->duration_hist[bucket]++;
	entry->total_ns += duration;
	if (ctx->ret < 0)
		entry->errors++;
	if (slot == futex_nr)
		s->futex_ops[futex_slot]++;

	return 0;
}

SEC("tracepoint/sched/sched_process_exit")
int on_thread_exit(void *ctx)
{
	/* TODO 4: Remove the exiting target thread's entry from syscall_start. */
	__u64 pid_tgid = bpf_get_current_pid_tgid();
	struct thread_time *thread;
	__u32 tid = pid_tgid;

	if (!is_target(pid_tgid >> 32))
		return 0;

	bpf_map_delete_elem(&syscall_start, &pid_tgid);

	thread = bpf_map_lookup_elem(&threads, &tid);
	if (thread)
		change_state(thread, tid, THREAD_EXITED, bpf_ktime_get_ns());

	return 0;
}

/* A CPU stops running prev and starts running next. */
SEC("tp_btf/sched_switch")
int BPF_PROG(on_sched_switch, bool preempt, struct task_struct *prev,
	     struct task_struct *next, unsigned int prev_state)
{
	bool from_target = is_target(prev->tgid);
	bool to_target = is_target(next->tgid);
	struct thread_time *thread;
	__u32 tid;
	__u64 now;

	if (!from_target && !to_target)
		return 0;

	now = bpf_ktime_get_ns();

	if (from_target) {
		tid = prev->pid;
		thread = get_thread(tid);
		if (thread && thread->state != THREAD_EXITED) {
			thread->times.context_switches++;
			/* A preempted thread is ready, whatever its state. */
			if (preempt || prev_state == TASK_RUNNING) {
				change_state(thread, tid, THREAD_RUNNABLE, now);
			} else {
				change_state(thread, tid, THREAD_BLOCKED, now);
				thread->wait = wait_reason(tid, prev_state);
			}
		}
	}

	if (to_target) {
		tid = next->pid;
		thread = get_thread(tid);
		if (thread && thread->state != THREAD_EXITED)
			change_state(thread, tid, THREAD_ON_CPU, now);
	}

	return 0;
}

/*
 * A wakeup begins. This runs in the context of the waker; sched_wakeup, which
 * follows, may run on the CPU of the woken thread.
 */
SEC("tp_btf/sched_waking")
int BPF_PROG(on_sched_waking, struct task_struct *task)
{
	struct thread_time *thread;
	__u32 tid = task->pid;

	if (!is_target(task->tgid))
		return 0;

	thread = bpf_map_lookup_elem(&threads, &tid);
	if (!thread)
		return 0;

	thread->waker.context = current_context();
	if (thread->waker.context == WAKER_INTERRUPT)
		__builtin_memset(thread->waker.comm, 0, COMM_LEN);
	else
		bpf_get_current_comm(thread->waker.comm, COMM_LEN);

	return 0;
}

SEC("tp_btf/sched_wakeup")
int BPF_PROG(on_sched_wakeup, struct task_struct *task)
{
	struct thread_time *thread;
	__u32 tid = task->pid;
	__u64 now;

	if (!is_target(task->tgid))
		return 0;

	/* A thread can also be woken before it had time to stop running. */
	thread = bpf_map_lookup_elem(&threads, &tid);
	if (thread && thread->state == THREAD_BLOCKED) {
		now = bpf_ktime_get_ns();
		count_wait(thread, now);
		change_state(thread, tid, THREAD_RUNNABLE, now);
	}

	return 0;
}

SEC("tp_btf/sched_wakeup_new")
int BPF_PROG(on_sched_wakeup_new, struct task_struct *task)
{
	struct thread_time *thread;
	__u32 tid = task->pid;

	if (!is_target(task->tgid))
		return 0;

	thread = get_thread(tid);
	if (thread && thread->state == THREAD_NEW)
		change_state(thread, tid, THREAD_RUNNABLE, bpf_ktime_get_ns());

	return 0;
}

/* The saved system call has a different layout on each architecture. */
struct pt_regs___x86 {
	unsigned long orig_ax;
	unsigned long si;
} __attribute__((preserve_access_index));

struct pt_regs___arm64 {
	int syscallno;
	__u64 regs[31];
} __attribute__((preserve_access_index));

static __always_inline struct wait_reason saved_call(struct task_struct *task)
{
	struct wait_reason none = { .slot = WAIT_NO_SYSCALL };
	void *regs = (void *)bpf_task_pt_regs(task);
	struct pt_regs___arm64 *arm64 = regs;
	struct pt_regs___x86 *x86 = regs;
	__u64 arg2 = 0;
	__s64 id = -1;

	if (bpf_core_field_exists(x86->orig_ax)) {
		id = BPF_CORE_READ(x86, orig_ax);
		arg2 = BPF_CORE_READ(x86, si);
	} else if (bpf_core_field_exists(arm64->syscallno)) {
		id = BPF_CORE_READ(arm64, syscallno);
		arg2 = BPF_CORE_READ(arm64, regs[1]);
	}

	return id < 0 ? none : describe_call(id, arg2);
}

/*
 * main.c runs the next two programs once, in this order, for each thread of the
 * process given on the command line. The first one starts all the others.
 */
SEC("iter/task")
int find_target(struct bpf_iter__task *ctx)
{
	struct task_struct *task = ctx->task;

	if (task && !task->exit_state)
		target_tgid = task->tgid;

	return 0;
}

/*
 * Find the state of the threads that already exist. Without this, a thread that
 * never changes its state (blocked forever, or alone on a CPU) would not be
 * seen.
 */
SEC("iter/task")
int scan_threads(struct bpf_iter__task *ctx)
{
	struct task_struct *task = ctx->task;
	struct running_syscall running = {};
	__u32 task_state;
	__u64 pid_tgid;
	__u64 now;
	__u32 tid;

	if (!task || !is_target(task->tgid) || task->exit_state)
		return 0;

	tid = task->pid;
	pid_tgid = (__u64)task->tgid << 32 | tid;
	task_state = task->__state;
	now = bpf_ktime_get_ns();

	if (task->on_cpu) {
		found_thread.state = THREAD_ON_CPU;
	} else if (task_state == TASK_RUNNING) {
		found_thread.state = THREAD_RUNNABLE;
	} else {
		found_thread.state = THREAD_BLOCKED;
		found_thread.wait = saved_call(task);
		if (task_state & (__TASK_STOPPED | __TASK_TRACED))
			found_thread.wait.slot = WAIT_STOPPED;

		if (found_thread.wait.slot < SYSCALL_SLOTS) {
			running.start = now;
			running.partial = 1;
			running.call = found_thread.wait;
			bpf_map_update_elem(&syscall_start, &pid_tgid, &running,
					    BPF_NOEXIST);
		}
	}

	/* If a scheduler event already added the thread, it knows better. */
	found_thread.start = now;
	found_thread.since = now;
	bpf_map_update_elem(&threads, &tid, &found_thread, BPF_NOEXIST);

	return 0;
}
