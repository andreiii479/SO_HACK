# eBPF Market Data Observer - Report

The longer tests behind this report are in [DETAILS.md](DETAILS.md).

## Summary

* **Sockets need one system call per message on each side, unless messages are batched.** Shared memory needs none to move data, only to wait for or wake the other process.
* **In `cpu-intensive`, TCP makes the most calls to move data** (10000 per process, compared to 10 for UNIX sockets and 0 for shm), because it sends one value per call.
* **In `io-intensive`, the disk is the bottleneck, not the IPC mechanism.** The consumers are blocked in `fsync` for about 90% of their run time.
* **The IPC mechanism decides how old a message is when it is processed:** the median is 29 ms for shm and 1434 ms for TCP.
* **We found and fixed a bug in the `cpu-intensive` shm workload** that could make it hang or crash.

## 1. Which IPC mechanism makes the most system calls? Why?

It depends on how the program uses the mechanism, more than on the mechanism itself. All totals are in section 4.

**`cpu-intensive`: TCP, if we count the calls that move data.** Both socket variants transfer 10000 values:

| IPC | How data is sent | Data calls per process |
| --- | ---------------- | ---------------------: |
| net | one value per call (`sendto`, `recvfrom`) | about 10000 |
| unix | up to 1024 values per call (`writev`, `readv`) | 10 |
| shm | written directly to memory | 0 |

The difference comes from batching, not from TCP.
The shm consumer has a larger total (52406), but almost all its calls are `futex`: they only synchronize, and their number depends on the cores used (section 2).

**`market-data`: the two socket variants are equal**, with one call per update on each side. The shm variant makes no call to move data.

**`io-intensive`: the consumers are almost equal**, with about 3 calls per update: `write`, `fsync`, and `recvfrom` (sockets) or `futex` (shm, to wake the producer).
For the producers, **shm makes the most calls**, about 2 per update: one `futex` to wait for space and one to wake the consumer. The sockets need one `sendto`.

## 2. Why does the `shm` variant behave differently from the socket ones?

With sockets, the kernel carries every message, so moving data needs system calls.
With shared memory, both processes map the same pages and access them directly. The kernel is needed only when a process must wait or be woken (`futex`). This gives two very different results:

* **`cpu-intensive`: the number of `futex` calls can be 0 or tens of thousands.** It depends on which process is faster. A slow consumer always finds a value waiting, so the two processes rarely want the lock at the same time. A fast consumer checks the empty buffer in a loop, so they often do. Pinned to different cores, the same program made 0 or 24278 calls ([DETAILS.md, section 1](DETAILS.md#1-futex-calls-in-cpu-intensive-shm)).
* **`io-intensive`: the advantage disappears.** The buffer holds only 100 updates and the consumer is slow, so the processes must synchronize for almost every update.

The run times of the `cpu-intensive` variants cannot be compared: shm processes 50000 values with more work for each, the sockets only 10000.

## 3. How does the histogram change between `cpu-intensive` and `io-intensive`?

**`cpu-intensive`:** over 99.8% of the shm and net calls take less than 10us. The time is spent in user space, so many calls do not mean a lot of time:

| Consumer | Calls | Time in system calls | Run time | On-CPU | Blocked |
| -------- | ----: | -------------------: | -------: | -----: | ------: |
| `cpu-intensive` shm | 52406 | 0.009 s | 48.0 s | 100% | 0% |
| `cpu-intensive` net | 10039 | 0.006 s | 7.9 s | 100% | 0% |
| `io-intensive` shm | 30016 | 2.89 s | 2.93 s | 9% | 90% |

**`io-intensive` consumers:** one third of the calls move to the `<1ms` bucket. These are the `fsync` calls, one per update, which wait for the disk.

**`io-intensive` producers:** the histogram shows how each mechanism slows down a producer that is too fast:

* **shm:** 9893 `futex` calls in `<1ms`. It sleeps often and briefly, until there is space for one update.
* **unix:** 47 `sendto` calls in `>=10ms`. It sleeps rarely and for long, when the socket buffer is full.
* **net:** it never blocks in `sendto`. The TCP buffers hold all 10000 updates.

## 4. Results

Totals over the whole run, including program startup (about 40 calls):

| Workload | IPC | Role | Calls | <10us | <100us | <1ms | <10ms | >=10ms |
| -------- | --- | ---- | ----: | ----: | -----: | ---: | ----: | -----: |
| market-data | shm | consumer | 40 | 33 | 6 | 1 | 0 | 0 |
| market-data | shm | producer | 45 | 39 | 5 | 1 | 0 | 0 |
| market-data | unix | consumer | 139 | 133 | 4 | 2 | 0 | 0 |
| market-data | unix | producer | 149 | 140 | 7 | 1 | 0 | 1 |
| market-data | net | consumer | 139 | 128 | 8 | 3 | 0 | 0 |
| market-data | net | producer | 148 | 140 | 6 | 1 | 0 | 1 |
| cpu-intensive | shm | consumer | 52406 | 52397 | 8 | 1 | 0 | 0 |
| cpu-intensive | shm | producer | 16076 | 16065 | 10 | 1 | 0 | 0 |
| cpu-intensive | unix | consumer | 48 | 31 | 15 | 1 | 0 | 1 |
| cpu-intensive | unix | producer | 54 | 45 | 7 | 1 | 0 | 1 |
| cpu-intensive | net | consumer | 10039 | 10021 | 15 | 2 | 1 | 0 |
| cpu-intensive | net | producer | 10043 | 10031 | 10 | 1 | 0 | 1 |
| io-intensive | shm | consumer | 30016 | 17528 | 2483 | 9999 | 6 | 0 |
| io-intensive | shm | producer | 19945 | 10027 | 16 | 9894 | 7 | 1 |
| io-intensive | unix | consumer | 30107 | 18554 | 1550 | 9998 | 4 | 1 |
| io-intensive | unix | producer | 10137 | 10076 | 12 | 1 | 0 | 48 |
| io-intensive | net | consumer | 30109 | 16394 | 3709 | 9997 | 9 | 0 |
| io-intensive | net | producer | 10136 | 10120 | 14 | 1 | 0 | 1 |

Each socket producer has one long `accept`, because `run.sh` starts the consumer 0.5 s later. The `io-intensive` shm producer waits for it in one long `futex`, after it fills the buffer.
The long call of the `cpu-intensive` unix consumer is a `readv` that waits 6.8 s, because the producer sends all its values at the end.

## 5. The observer

It attaches to a process by PID and prints one JSON line per second.
`sys_enter` saves the entry time of the call, `sys_exit` computes its duration and updates the counters, and `sched_process_exit` removes finished threads.

* `syscall_start` is a hash map shared by all CPUs, because a thread can enter a call on one CPU and leave it on another.
* `stats` is a per-CPU array, so CPUs update their counters without locks.
* The kernel counters are never reset, because that could lose calls. `main.c` subtracts the previous total instead.

The duration is elapsed time, so it includes the time spent blocked. A call is counted when it **returns**.

## 6. How the data was collected

Linux 6.14, glibc 2.41, AMD Ryzen AI 9 HX 370 (24 CPUs, fast Zen 5 and slower Zen 5c cores), ext4 on an NVMe disk.

The original `run.sh` started the observer after the program and missed the first calls. For `market-data` it missed everything, because those programs live for only a few milliseconds.
Our version creates the process paused, attaches the observer, and only then lets the program start.

## 7. Additional tasks

### 7.1. Per-syscall breakdown

**What it does:** shows the count, errors, total time and histogram of each system call used in that second.

**How it is measured:** `sys_exit` also updates an entry indexed by the system call number. Numbers that do not fit are counted as `other`, so no call is lost.

**Example** (`io-intensive` shm consumer, second 2):

```json
"fsync":{"count":3484,"errors":0,"total_us":950035,"duration_histogram":[0,0,3484,0,0]},
"futex":{"count":3489,"errors":0,"total_us":5002,"duration_histogram":[3487,2,0,0,0]}
```

**What it shows:** the two calls have almost the same count, but over the whole run `fsync` takes 96% of the system call time and `futex` 0.5%.
We checked this by calling `fsync` only every 10 updates: the unix consumer became 7 times faster ([DETAILS.md, section 2](DETAILS.md#2-calling-fsync-less-often)).

### 7.2. Message latency and queue length

**What it does:** connects the latency seen by the application with the kernel metrics.

**How it is measured:** the `io-intensive` consumers log the age of each update. Median latency x updates per second estimates how many updates wait in line.

**Example** (`updates.log`): `[UPDATE] ACGL 1708 -> 1825 [latency: 29280540 ns]`

| IPC | Median latency | Updates per second | Estimated queue |
| --- | -------------: | -----------------: | --------------: |
| shm | 29.3 ms | 3484 | 102 |
| unix | 47.7 ms | 3395 | 162 |
| net | 1434 ms | 3312 | 4748 |

**What it shows:** all consumers are equally fast, limited by `fsync`, but the queues differ. The shm estimate matches its buffer of 100 updates.
A larger buffer does not make the system faster. The producer finishes earlier, but each update is older when it is processed, which is bad for market data.

### 7.3. Comparison with `strace -c`

**What it does:** checks that the observer counts correctly.

**How it is measured:** we ran the same programs once with the observer and once with `strace -f -c`.

**Example** (`io-intensive` shm consumer):

| Call | Observer | `strace` |
| ---- | -------: | -------: |
| `fsync` | 10001 | 10001 |
| `write` | 10066 | 10066 |
| `futex` | 9908 | 11921 |
| all others | 41 | 41 |

**What it shows:** only `futex` differs, because it depends on timing, which `strace` changes. For the six `market-data` programs (660 calls), the counts of every system call are identical.

### 7.4. Time accounting

**What it does:** splits each second into on-CPU, waiting for a CPU (runnable) and blocked, and names the system call it is blocked in.

**How it is measured:** `sched_switch` and `sched_wakeup` show when a thread changes its state. The current state is included in every sample, so a long wait is visible before it ends.

**Example** (`io-intensive` shm consumer, second 2):

```json
"elapsed_ms":1000.589,"on_cpu_ms":93.221,"runnable_delay_ms":11.224,"blocked_ms":896.136,"blocked_in_ms":{"fsync":896.136}
```

**What it shows:** the three parts add up to the elapsed time, and the largest one shows what limits each program (without the pause made by `run.sh`):

| Program | On-CPU | Waiting for a CPU | Blocked | Limited by |
| ------- | -----: | ----------------: | ------: | ---------- |
| `cpu-intensive` shm consumer | 100% | 0% | 0% | its own computation |
| `cpu-intensive` unix consumer | 49% | 0% | 51% (`readv`) | computation and the producer |
| `io-intensive` shm producer | 2% | 0% | 98% (`futex`) | the consumer |
| `io-intensive` shm consumer | 9% | 1% | 90% (`fsync`) | the disk |

The last two rows explain each other: the producer waits for the consumer, and the consumer waits for the disk (confirmed in section 7.6).

![Where the time of each program goes](plots/time.png)

### 7.5. Waits that have not ended

**What it does:** shows the longest wait that is still in progress, so a process that hangs is visible. For `futex`, it also shows the operation.

**How it is measured:** every sample includes the current state of each thread. The threads that exist when the observer starts are found with a BPF iterator (`iter/task`), so it also works for a process that already hangs.

**Example** (`tests/private-mutex.sh`, a small program with the mistake from section 8, 3 seconds after attaching):

```json
"syscall_count":0,"current_wait":{"tid":141377,"blocked_in_ms":{"futex":3002.813},"futex_op":"FUTEX_WAIT_PRIVATE"}
```

**What it shows:** the system call count is 0, as for a healthy program that only computes. The current wait shows the hang, and `PRIVATE` shows its cause: the mutex is used by two processes.

### 7.6. Who ended each wait

**What it does:** names the process that ended each wait.

**How it is measured:** `sched_waking` runs in the process that wakes the other one, so we save its name. If a device or a timer ends the wait, the process that was running is unrelated, so we report `interrupt`.

**Example** (`io-intensive` shm producer, second 2):

```json
"woken_by":[{"waker":"io-shm-consumer","waits":3409,"blocked_in_ms":{"futex":977.896}}]
```

**What it shows**, for the whole `io-intensive` shm runs:

| Program | Blocked in | Woken by | Waits | Time |
| ------- | ---------- | -------- | ----: | ---: |
| producer | `futex` | `io-shm-consumer` | 9911 | 3.32 s |
| consumer | `fsync` | `jbd2` (the ext4 journal) | 10000 | 2.52 s |
| consumer | `fsync` | `interrupt` | 9994 | 0.11 s |

This is the whole chain: the producer waits for the consumer, which waits for the file system journal.
There is about one journal wait per update, which explains why calling `fsync` less often helps so much.

## 8. A bug in the `cpu-intensive` shm workload

`producer.c` initialized a mutex used by two processes with default attributes, which make it private to one process. A process could sleep forever (the unlock never wakes it) or crash (both processes hold the lock).

With extra CPU load, the original failed in 18 of 18 runs (12 hangs, 6 crashes) and the fixed version in 0 of 21 ([DETAILS.md, section 5](DETAILS.md#5-the-mutex-bug)).
The fix is `PTHREAD_PROCESS_SHARED`, as in the other shm workloads. The assignment asks us not to modify the workloads, but this fix was allowed.

## 9. Limitations

* Each result comes from a single run, so small differences are not significant.
* The programs were not pinned to cores, so the number of `futex` calls in `cpu-intensive` shm can be very different in another run.
* On-CPU time does not separate useful work from checking an empty buffer in a loop.
* A call that never returns is not in the system call counts. Only the time accounting shows it (section 7.5).

## To do before submitting (remove this section)

* [ ] Add the other plots, if we want them (`plots/time.png` is in section 7.4).
