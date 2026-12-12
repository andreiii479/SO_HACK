# eBPF Market Data Observer - Report

The longer tests behind this report are in [DETAILS.md](DETAILS.md).

## Summary

* **Sockets need one system call per message on each side, unless messages are batched.** Shared memory needs none to move data, only to wait for or wake the other process.
* **In `cpu-intensive`, TCP makes the most calls to move data** (10000 per process, compared to 10 for UNIX sockets and 0 for shm), because it sends one value per call.
* **In `io-intensive`, flushing the log (`fsync`) is the bottleneck, not the IPC mechanism.** The consumers are blocked in `fsync` for about 91% of their run time.
* **The queue decides how old a message is when it is processed, not the IPC mechanism.** At a steady 1000 updates per second, the median is between 5 and 11 us for all three. When the updates come in bursts, it is about 70 ms for all three.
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
The shm consumer has a larger total (50622), but almost all its calls are `futex`: they only synchronize, and their number depends on the cores used (section 2).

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
| `cpu-intensive` shm | 50622 | 0.009 s | 48.0 s | 100% | 0% |
| `cpu-intensive` net | 10039 | 0.006 s | 7.7 s | 100% | 0% |
| `io-intensive` shm | 30014 | 2.84 s | 2.87 s | 8% | 91% |

**`io-intensive` consumers:** one third of the calls move to the `<1ms` bucket. These are the `fsync` calls, one per update, which wait until the file system has saved the log.

**`io-intensive` producers:** the histogram shows how each mechanism slows down a producer that is too fast:

* **shm:** 9891 `futex` calls in `<1ms`. It sleeps often and briefly, until there is space for one update.
* **unix:** 47 `sendto` calls in `>=10ms`. It sleeps rarely and for long, when the socket buffer is full.
* **net:** it never blocks in `sendto`. The TCP buffers hold all 10000 updates.

![How long the system calls take](plots/histogram.png)

## 4. Results

Totals over the whole run, including program startup (about 40 calls):

<!-- table: calls (made by tables.sh) -->
| Workload | IPC | Role | Calls | <10us | <100us | <1ms | <10ms | >=10ms |
| -------- | --- | ---- | ----: | ----: | -----: | ---: | ----: | -----: |
| market-data | shm | consumer | 40 | 34 | 5 | 1 | 0 | 0 |
| market-data | shm | producer | 45 | 40 | 4 | 1 | 0 | 0 |
| market-data | unix | consumer | 139 | 133 | 4 | 2 | 0 | 0 |
| market-data | unix | producer | 149 | 139 | 8 | 1 | 0 | 1 |
| market-data | net | consumer | 139 | 126 | 10 | 3 | 0 | 0 |
| market-data | net | producer | 148 | 135 | 11 | 1 | 0 | 1 |
| cpu-intensive | shm | consumer | 50622 | 50614 | 6 | 2 | 0 | 0 |
| cpu-intensive | shm | producer | 17006 | 16994 | 11 | 1 | 0 | 0 |
| cpu-intensive | unix | consumer | 48 | 32 | 14 | 1 | 0 | 1 |
| cpu-intensive | unix | producer | 54 | 42 | 10 | 1 | 0 | 1 |
| cpu-intensive | net | consumer | 10039 | 10024 | 11 | 3 | 1 | 0 |
| cpu-intensive | net | producer | 10043 | 10028 | 13 | 1 | 0 | 1 |
| io-intensive | shm | consumer | 30014 | 18888 | 1124 | 9993 | 9 | 0 |
| io-intensive | shm | producer | 19943 | 10029 | 13 | 9892 | 8 | 1 |
| io-intensive | unix | consumer | 30107 | 19064 | 1040 | 9998 | 5 | 0 |
| io-intensive | unix | producer | 10137 | 10074 | 14 | 1 | 0 | 48 |
| io-intensive | net | consumer | 30109 | 18668 | 1437 | 9999 | 5 | 0 |
| io-intensive | net | producer | 10136 | 10121 | 13 | 1 | 0 | 1 |
<!-- end -->

Each socket producer has one long `accept`, because `run.sh` starts the consumer 0.5 s later. The `io-intensive` shm producer waits for it in one long `futex`, after it fills the buffer.
The long call of the `cpu-intensive` unix consumer is a `readv` that waits 6.6 s, because the producer sends all its values at the end.

## 5. The observer

It attaches to a process by PID and prints one JSON line per second.
`sys_enter` saves the entry time of the call, `sys_exit` computes its duration and updates the counters, and `sched_process_exit` removes finished threads.

* `syscall_start` is a hash map shared by all CPUs, because a thread can enter a call on one CPU and leave it on another.
* `stats` is a per-CPU array, so CPUs update their counters without locks.
* The kernel counters are never reset, because that could lose calls. `main.c` subtracts the previous total instead.

The duration is elapsed time, so it includes the time spent blocked. A call is counted when it **returns**.

The kernel looks up the PID from the command line in the PID namespace of the observer (with a BPF iterator), so the observer also works inside another PID namespace, like the one of a container. If there is no such process, it stops with an error.

## 6. How the data was collected

Linux 6.14, glibc 2.41, AMD Ryzen AI 9 HX 370 (24 CPUs, fast Zen 5 and slower Zen 5c cores), ext4 on an NVMe disk.

The original `run.sh` started the observer after the program and missed the first calls. For `market-data` it missed everything, because those programs live for only a few milliseconds.
Our version creates the process paused, attaches the observer, and only then lets the program start.

`./run-all.sh` makes all the captures, charts and tables again. `./check.sh` runs the tests of the observer, checks the 18 captures, and fails if a table made from them is different in this report.

The experiments from sections 7.7 to 7.10 ran in a virtual machine with the official system (Ubuntu 26.04, Linux 7.0, 4 CPUs, on the same laptop), and the one from 7.11 on the laptop. The scripts are in `experiments/`, and every single run is in `results/experiments/`.
An idle core of this laptop needs about 2 seconds of load to go from 2 to 5 GHz, so the scripts for 7.9 and 7.10 keep both cores busy for 3 seconds before every run.

## 7. Additional tasks

### 7.1. Per-syscall breakdown

**What it does:** shows the count, errors, total time and histogram of each system call used in that second.

**How it is measured:** `sys_exit` also updates an entry indexed by the system call number. Numbers that do not fit are counted as `other`, so no call is lost.

**Example** (`io-intensive` shm consumer, second 2):

```json
"fsync":{"count":3466,"errors":0,"total_us":955578,"duration_histogram":[0,0,3464,2,0]},
"futex":{"count":3469,"errors":0,"total_us":5065,"duration_histogram":[3468,1,0,0,0]}
```

**What it shows:** the two calls have almost the same count, but over the whole run `fsync` takes 97% of the system call time and `futex` 0.5%.

![The calls that are frequent are not the ones that take time](plots/calls-vs-time.png)

We checked this by calling `fsync` only every 10 updates: the unix consumer became 7 times faster ([DETAILS.md, section 2](DETAILS.md#2-calling-fsync-less-often)).

### 7.2. Message latency and queue length

**What it does:** connects the latency seen by the application with the kernel metrics.

**How it is measured:** the `io-intensive` consumers log the age of each update. Median latency x updates per second estimates how many updates wait in line.

**Example** (`updates.log`): `[UPDATE] ANTX 429 -> 429 [latency: 28588945 ns]`

<!-- table: queue (made by tables.sh) -->
| IPC | Median latency | p99 | Updates per second | Estimated queue |
| --- | -------------: | --: | -----------------: | --------------: |
| shm | 28.3 ms | 38.8 ms | 3466 | 98 |
| unix | 49.2 ms | 83.0 ms | 3467 | 171 |
| net | 1497 ms | 2859 ms | 3472 | 5199 |
<!-- end -->

The shm values do not include the first 101 updates, which wait for `run.sh` to start the consumer. With them, the p99 is about 0.6 s ([DETAILS.md, section 3](DETAILS.md#3-message-latency-and-queue-length)).

**What it shows:** all consumers are equally fast, limited by `fsync`, but the queues differ. The shm estimate matches its buffer of 100 updates.
A larger buffer does not make the system faster. The producer finishes earlier, but each update is older when it is processed, which is bad for market data.
The shm updates look newer only because the producer waits for space **before** it creates the next one. Section 7.11 measures the latency without this effect.

### 7.3. Comparison with `strace -c`

**What it does:** checks that the observer counts correctly.

**How it is measured:** we ran the same programs once with the observer and once with `strace -f -c`.

**Example** (`io-intensive` shm consumer):

| Call | Observer | `strace` |
| ---- | -------: | -------: |
| `fsync` | 10001 | 10001 |
| `write` | 10066 | 10066 |
| `futex` | 9906 | 11921 |
| all others | 41 | 41 |

**What it shows:** only `futex` differs, because it depends on timing, which `strace` changes. For the six `market-data` programs (660 calls), the counts of every system call are identical.

### 7.4. Time accounting

**What it does:** splits each second into on-CPU, waiting for a CPU (runnable) and blocked, and names the system call it is blocked in.

**How it is measured:** `sched_switch` and `sched_wakeup` show when a thread changes its state. The current state is included in every sample, so a long wait is visible before it ends.

**Example** (`io-intensive` shm consumer, second 2):

```json
"elapsed_ms":1000.607,"on_cpu_ms":87.905,"runnable_delay_ms":10.210,"blocked_ms":902.482,"blocked_in_ms":{"fsync":902.482}
```

**What it shows:** the three parts add up to the elapsed time, and the largest one shows what limits each program (without the pause made by `run.sh`):

| Program | On-CPU | Waiting for a CPU | Blocked | Limited by |
| ------- | -----: | ----------------: | ------: | ---------- |
| `cpu-intensive` shm consumer | 100% | 0% | 0% | its own computation |
| `cpu-intensive` unix consumer | 49% | 0% | 51% (`readv`) | computation and the producer |
| `io-intensive` shm producer | 2% | 0% | 98% (`futex`) | the consumer |
| `io-intensive` shm consumer | 8% | 1% | 91% (`fsync`) | flushing the log |

The same data also gives `cpu_percent`, `cpu_time_ms` (since the observer started), `off_cpu_time_ms`, `context_switches`, and `runnable_in_ms`, the waiting time for each system call.

The last two rows explain each other: the producer waits for the consumer, and the consumer waits for `fsync` (section 7.6 shows who ends these waits).

![Where the time of each program goes](plots/time.png)

### 7.5. Waits and calls that have not ended

**What it does:** shows the longest wait that is still in progress, so a process that hangs is visible. For `futex`, it also shows the operation.

**How it is measured:** every sample includes the current state of each thread. The threads that exist when the observer starts are found with a BPF iterator (`iter/task`), so it also works for a process that already hangs.

**Example** (`tests/private-mutex.sh`, a small program with the mistake from section 8, 3 seconds after attaching):

```json
"syscall_count":0,"current_wait":{"tid":176789,"blocked_in_ms":{"futex":3003.502},"futex_op":"FUTEX_WAIT_PRIVATE"}
```

**What it shows:** the system call count is 0, as for a healthy program that only computes. The current wait shows that the thread was still blocked in `futex` at the end of the capture. `PRIVATE` shows the cause: the mutex is used by two processes.

A call can sleep several times, so `current_call` also shows the age of the oldest call in progress, split into the same three states. For a call that began before the observer, the age is only a minimum. From the `io-intensive` shm consumer:

```json
"current_call":{"tid":172237,"age_ms":{"fsync":0.695},"age_is_minimum":false,"on_cpu_ms":0.007,"runnable_ms":0.001,"blocked_ms":0.687}
```

### 7.6. Who ended each wait

**What it does:** names the process that ended each wait.

**How it is measured:** `sched_waking` runs in the process that wakes the other one, so we save its name. If a device or a timer ends the wait, the process that was running is unrelated, so we report `interrupt`.

* `(softirq)` after a name means that the kernel ended the wait in a software interrupt while that process was running. For TCP on the same machine, it is normally the process that sent the data, for example `md-net-producer (softirq)`.
* A wait is counted when it ends, with its full length. One second can therefore show more than 1000 ms: the `cpu-intensive` unix consumer has one `readv` wait of 6632 ms.
* The kernel keeps only 15 characters of a name, so `io-unix-consumer` appears as `io-unix-consume`.

**Example** (`io-intensive` shm producer, second 2):

```json
"woken_by":[{"waker":"io-shm-consumer","waits":3597,"blocked_in_ms":{"futex":979.645}}]
```

**What it shows**, for the whole `io-intensive` shm runs:

| Program | Blocked in | Woken by | Waits | Time |
| ------- | ---------- | -------- | ----: | ---: |
| producer | `futex` | `io-shm-consumer` | 9910 | 3.20 s |
| consumer | `fsync` | `jbd2` (the ext4 journal) | 10000 | 2.50 s |
| consumer | `fsync` | `interrupt` | 9994 | 0.11 s |

Kernel workers (`kworker`) ended the other 121 waits of the consumer, 4 ms in total.

This is the whole chain: the producer waits for the consumer, which waits for the file system journal.
There is about one journal wait per update, which explains why calling `fsync` less often helps so much.

### 7.7. A test with a known answer

**What it does:** checks that each state is the right one. The fact that they add up does not prove it.

**How it is measured:** `tests/known-answer.sh` runs a program that computes, sleeps, then competes with another process for its core, 3 seconds each. The program measures itself with other clocks (`CLOCK_THREAD_CPUTIME_ID`), and the test compares the two. It also runs with two threads.

**Example** (one thread):

| State | Observer | Program |
| ----- | -------: | ------: |
| on-CPU | 4499.7 ms | 4497.3 ms |
| waiting for a CPU | 1501.8 ms | 1503.5 ms |
| blocked in `clock_nanosleep` | 3000.1 ms | 3000.1 ms |

**What it shows:** the largest difference is 0.1%. The test accepts 1%, to leave room for a busy machine.

### 7.8. CPU time per message

**What it does:** shows how much CPU time a system call costs for each message.

**How it is measured:** the duration of a call includes the time spent blocked and the time spent waiting for a CPU. We measure both for each system call, so we subtract them. Each program transfers 10000 messages.

**Example:**

<!-- table: cost (made by tables.sh) -->
| Program | Call | Time in the calls | Blocked | Waiting for a CPU | On-CPU, per message |
| ------- | ---- | ----------------: | ------: | ----------------: | ------------------: |
| `cpu-intensive` net producer | `sendto` | 41.3 ms | 0.0 ms | 0.0 ms | 4.13 us |
| `cpu-intensive` unix producer | `writev` | 0.1 ms | 0.0 ms | 0.0 ms | 0.01 us |
| `io-intensive` net producer | `sendto` | 6.5 ms | 0.0 ms | 0.0 ms | 0.65 us |
| `io-intensive` unix producer | `sendto` | 5452.4 ms | 5446.4 ms | 0.2 ms | 0.58 us |
| `io-intensive` shm producer | `futex` | 6076.2 ms | 5996.4 ms | 26.2 ms | 5.36 us |
| `io-intensive` shm consumer | `fsync` | 5421.7 ms | 5076.6 ms | 90.7 ms | 25.44 us |
<!-- end -->

**What it shows:**

* Batching makes a `cpu-intensive` value hundreds of times cheaper to send with a UNIX socket (1024 values per call) than with TCP (one per call).
* The number of calls and their duration can both mislead. The `io-intensive` unix producer spends 545 us in `sendto` for each update, but only 0.58 us of that is work.

### 7.9. Extra CPU load

**What it does:** checks if the observer can explain a program that is slow because of another one.

**How it is measured:** `experiments/competitor.sh` runs the `cpu-intensive` net consumer 5 times alone and 5 times with a busy loop on the same core, alternately. Each value is the median, with the smallest and the largest.

**Example:**

<!-- table: competitor (made by tables.sh) -->
| Condition | Run time (ms) | On-CPU (ms) | Waiting for a CPU (ms) | Blocked (ms) |
| --------- | ------------: | ----------: | ---------------------: | -----------: |
| alone | 4709 (4678-4710) | 4708 (4677-4709) | 0.1 (0.1-0.2) | 0.6 (0.5-1.5) |
| with a competitor | 9552 (9510-9557) | 4774 (4754-4777) | 4775 (4753-4777) | 0.5 (0.5-0.5) |
<!-- end -->

![Run time with and without a competitor](plots/competitor.png)

**What it shows:** the program does the same work, and waiting for a CPU explains almost all the extra time. The system calls cannot show this: the program makes the same calls in both cases.

### 7.10. Overhead of the observer

**What it does:** measures how much the observer slows down a program, compared with `strace -c`.

**How it is measured:** `experiments/overhead.sh` alternates between the conditions, 10 runs of each, on the same cores. The worst case is a loop of `getppid`, one of the cheapest system calls.

**Example:**

<!-- table: overhead_loop (made by tables.sh) -->
| `getppid` in a loop, with | Time per call (ns) |
| ------------------------- | -----------------: |
| nothing | 43.7 (43.5-43.9) |
| the observer, on another process | 80.6 (79.9-81.8) |
| the observer | 168 (168-169) |
| strace -c | 33142 (32996-33221) |
<!-- end -->

<!-- table: overhead_programs (made by tables.sh) -->
| Run time (ms), with | `io-intensive` unix consumer | `cpu-intensive` net consumer |
| ------------------- | ---------------------------: | ----------------------------: |
| nothing | 4852 (4752-4933) | 4727 (4717-4734) |
| the observer | 4910 (4832-4974) | 4732 (4729-4741) |
| strace -c | 6177 (6062-6328) | 5275 (5254-5301) |
<!-- end -->

**What it shows:**

* **Real programs:** the observer adds 1.2% to the run time of the `io-intensive` consumer and 0.1% to the `cpu-intensive` one, less than the difference between two runs. `strace` adds 27% and 12%.
* **Worst case:** the observer adds about 0.12 us to each system call, and `strace` 33 us.
* Other processes pay too, about 0.04 us per call: the eBPF programs start for every process and only then check the PID.

### 7.11. Steady rate and bursts

**What it does:** measures the latency of the IPC mechanisms when the producer has a rate, like a real market data feed. The original producers send everything at once, so section 7.2 measures the queue.

**How it is measured:** `experiments/bursts.sh` runs the original programs with a small library loaded before them (`LD_PRELOAD`), which makes the producer wait until each update is due. The rate is always 1000 updates per second: evenly spaced, or 500 updates twice per second. The latency is measured from the time when the update was due. Each value is the median of 5 runs, with the smallest and the largest.

**Example:**

<!-- table: bursts (made by tables.sh) -->
| Producer | Median (ms) | p99 (ms) | Maximum (ms) |
| -------- | ----------: | -------: | -----------: |
| shm, evenly spaced | 0.00539 (0.00536-0.00543) | 0.224 (0.0156-0.318) | 7.79 (3.94-8.19) |
| shm, in bursts | 70.4 (69.9-79.3) | 138 (136-160) | 152 (147-184) |
| unix, evenly spaced | 0.0063 (0.00625-0.00638) | 0.19 (0.0175-0.491) | 8.07 (3.96-8.46) |
| unix, in bursts | 70.4 (69.4-76.3) | 139 (136-149) | 152 (150-167) |
| net, evenly spaced | 0.011 (0.0109-0.0111) | 0.397 (0.17-0.674) | 8.14 (7.9-8.27) |
| net, in bursts | 70.1 (69.6-70.7) | 137 (136-140) | 152 (147-156) |
<!-- end -->

![Latency of each update](plots/bursts.png)

**What it shows:**

* **At a steady rate, all three mechanisms are fast.** TCP needs 2 times longer than shm, but the difference is only 6 us.
* **In bursts, they are equally slow**, although the average rate is the same. The latency grows during each burst, because the consumer needs about 0.3 ms for the `fsync` of each update, and then it recovers.
* So a faster IPC mechanism would not help here. A faster consumer would.

## 8. A bug in the `cpu-intensive` shm workload

`producer.c` initialized a mutex used by two processes with default attributes, which make it private to one process. A process could sleep forever (the unlock never wakes it) or crash (both processes hold the lock).

With extra CPU load, the original failed in 18 of 18 runs (12 hangs, 6 crashes) and the fixed version in 0 of 21 ([DETAILS.md, section 5](DETAILS.md#5-the-mutex-bug)).
`experiments/hang.sh` runs the original version until it hangs. In the saved capture (`results/experiments/hang.json`), the process was still in `FUTEX_WAIT_PRIVATE` after 6 seconds, with 0 system calls per second.

The fix is `PTHREAD_PROCESS_SHARED`, as in the other shm workloads. The assignment asks us not to modify the workloads, but the organizers allowed this fix. It is the only change to them.

## 9. Limitations

* Each result comes from a single run, so small differences are not significant.
* The programs were not pinned to cores, so the number of `futex` calls in `cpu-intensive` shm can be very different in another run.
* On-CPU time does not separate useful work from checking an empty buffer in a loop.
* A call that never returns is not in the system call counts. Only the time accounting shows it (section 7.5).
* We measured the time in `fsync` and who ended it, but not the storage device itself.
