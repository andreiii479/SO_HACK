# eBPF Market Data Observer

Our C/eBPF observer follows a Linux process by PID and reports one JSON sample per second. On the shared-memory I/O workload, it showed **why the producer waited**: the consumer spent **91% of its active run blocked in `fsync`**, leaving the producer waiting for space in the buffer.

## Required observer — six TODOs

| TODO | Implementation |
| --- | --- |
| 1 · **Latency histogram** | Classify elapsed time into five buckets with boundaries at 10 µs, 100 µs, 1 ms and 10 ms. |
| 2 · **Syscall entry** | Save a monotonic timestamp per target thread in a shared BPF map. Count failed inserts. |
| 3 · **Syscall exit** | Count negative returns, match the entry, update the histogram and remove the timestamp. Count unmatched exits separately. |
| 4 · **Thread exit** | Discard any outstanding entry when its thread exits. |
| 5 · **Interval deltas** | Subtract consecutive cumulative samples to report activity in each second. |
| 6 · **Per-CPU aggregation** | Read every CPU’s counters and sum them before calculating the interval delta. |

## Why we chose these bonuses

Our team chose the extensions around one question: **why is a process slow?**

- **Start with the histogram.** About a third of the I/O consumers' calls took 100 µs to 1 ms. Counting calls by name showed that the calls in this range were mainly `fsync`.
- **Follow the thread.** A computing thread and a blocked thread can both complete zero syscalls in a second. We measured time on CPU, time ready to run and time blocked. Inspecting open calls and recording wakeups let us identify what a thread was waiting in and who woke it.
- **Check the labels.** Three state totals can add up even when time is assigned to the wrong state. We designed a workload with known compute, sleep and contention phases and compared the observer with the program's own clocks.
- **Control the input.** The supplied producers send updates as fast as possible, mixing queue buildup into the latency measurement. We kept the original workloads intact for this experiment and compared evenly spaced updates with bursts at the same average rate.

We left memory usage, page faults and thread lifecycle tracing outside this investigation. The supplied workloads are single-threaded, and the measurements above address the delays we observed.

## Bonuses — what we measured

| Extension | How we measured it | Evidence |
| --- | --- | --- |
| **Per-syscall breakdown and CPU cost per message** | On `sys_exit`, we update an entry indexed by syscall number. CPU cost is the time in the call minus the blocked and runnable time. | Each syscall has a count, error total, elapsed time and histogram. The Ubuntu 26.04 VM measurements separate the time a producer spends inside a send from the time it actually runs on CPU. [Per-message costs](DETAILS.md#68-cpu-time-per-message) |
| **Scheduler accounting** | `sched_switch` and `sched_wakeup` events show when a thread changes state. We alternated five runs alone with five runs next to a busy loop. | We split thread time into running, runnable and blocked. Adding a competitor on the same core raised median runtime from **4.71 s to 9.55 s**. The consumer spent **4.78 s waiting for CPU**. |
| **Unfinished calls and wakeups** | Every sample includes the current state of each thread. A BPF iterator finds threads that were already waiting, and `sched_waking` runs in the context of the waker. | With zero completed calls, the observer identified a thread still in `FUTEX_WAIT_PRIVATE`. In the I/O captures it identified the consumer waking the SHM producer and the ext4 journal thread ending about **10,000 waits** during the consumer’s `fsync` calls. |
| **Message latency and queue estimates** | The I/O consumers log the age of each update. Queue length is median age × updates per second. For bursts, an `LD_PRELOAD` library paces the original producers. | Consumer logs and processing rates gave approximate queues of **98 updates for SHM, 171 for UNIX and 5,199 for TCP**. At the same average rate of 1,000 updates/s, median latency rose from **5–11 µs** with evenly spaced arrivals to **about 70 ms** in bursts. |
| **Validation and tracing overhead** | We compared counts with separate `strace -f -c` runs, and times with the clocks of a test program. For overhead, we alternated runs with and without tracing. | The observer and `strace -c` both counted **10,001 `fsync` calls** in the SHM I/O consumer. One- and two-thread timing tests passed the **1% tolerance**. Across ten runs per condition, median runtime increased by **1.2%** for the I/O UNIX consumer and **0.1%** for the CPU TCP consumer. |

**Example output.** One second of the SHM I/O consumer, shortened. It was blocked in `fsync` for 902 of 1,000 ms, and `jbd2`, the ext4 journal, ended most of that wait:

```json
{"syscall_count":10424,"on_cpu_ms":87.905,"runnable_delay_ms":10.210,"blocked_in_ms":{"fsync":902.482},
 "woken_by":[{"waker":"jbd2/nvme0n1p2-","waits":3467,"blocked_in_ms":{"fsync":864.472}}],
 "syscalls":{"fsync":{"count":3466,"errors":0,"total_us":955578,"duration_histogram":[0,0,3464,2,0]}}}
```

**Bug found in the supplied workload.** The CPU/SHM producer initialized a process-private mutex in shared memory. Under load, the original failed in **18/18** trials (12 hangs, 6 crashes). With the organizer-approved `PTHREAD_PROCESS_SHARED` fix, it failed in **0/21**. [Reproduction and fix](DETAILS.md#5-the-mutex-bug)

The observer shows the hang, although the process completes no syscalls. This is the last second of a captured run, shortened:

```json
{"syscall_count":0,"on_cpu_ms":0.000,"blocked_ms":1000.176,"current_wait":{"tid":8573,"blocked_in_ms":{"futex":5977.675},"futex_op":"FUTEX_WAIT_PRIVATE"}}
```

![States of the process that hung, second by second](submission/plots/hang.png)

Until second 75, the process runs or waits for a CPU, because the test adds other programs on its core. From second 76, it is blocked in `futex`. `./live.sh submission/results/experiments/hang.json` prints the same capture as one readable line per second, and `./live.sh <PID>` does this for a running process.

## Analysis — three workloads, three IPCs, both roles

![Distribution of completed syscall durations across the 18 producer and consumer captures](submission/plots/histogram.png)

- **Which IPC makes the most calls?** In `market-data`, both socket consumers made **139** calls, versus **40** for SHM. In `cpu-intensive`, TCP made about **10,000 data-transfer calls** per role and batched UNIX made **10**. The SHM consumer had the highest *total* at **50,622**, mostly synchronization. In `io-intensive`, SHM led among producers at **19,943** calls. All three consumers made about **30,000**.
- **Why does SHM differ?** Its producer and consumer exchange data through mapped pages. Kernel calls arise when threads wait or wake each other. In the I/O workload, the 100-update buffer filled while the consumer flushed its log, so synchronization occurred on nearly every update.
- **What changes in the histogram?** For the TCP consumer, **99.85%** of CPU-workload calls finished below **10 µs**. The Collatz computation ran in userspace between calls. In the I/O workload, **one third** of the consumer’s calls fell in **100 µs–1 ms**, mainly from one `fsync` per update.

**Measurement scope.** The 18 main captures are single runs on the laptop, including startup. SHM processed 50,000 values with more Collatz work per value; the socket variants processed 10,000. The burst experiment also used the laptop. The per-message cost table, controlled scheduler tests and overhead experiments use a four-CPU Ubuntu 26.04 VM (Linux 7.0) on the same laptop. The laptop has an AMD Ryzen AI 9 HX 370 (24 CPUs), Linux 6.14 and ext4 on NVMe.

**What we changed in the supplied code.** The original `run.sh` attached the observer after the program had started, which missed the short `market-data` runs completely. Our version, `run-one.sh`, starts the program paused and attaches the observer before it runs. The mutex fix is our only change to the supplied workloads.

**Reproducing.** The results and charts used here are in `submission/`. `./run.sh` makes new captures and charts in `results/` and `plots/`. `./check.sh` tests the observer and checks the submitted captures against the tables in `DETAILS.md`.

[All 18 capture totals](DETAILS.md#capture-totals) · [Bonus methods, samples and plots](DETAILS.md#6-bonus-measurements) · [Raw results](submission/results/)

## AI usage

**The project ideas and experimental choices came from our team.** We chose the questions, decided which measurements could answer them, and set the checks for interpreting the results. We used **Claude on native Linux** and **Codex on WSL** to implement those ideas. AI tools generated code, helped debug the implementation, suggested fixes and tests, and helped edit the report. An early WSL capture returned all zeros because the runner passed the PID visible inside the distribution while the eBPF filter compared it with the PID in the kernel's initial namespace. We used that failure to debug process selection. Those WSL troubleshooting runs are separate from the laptop and Ubuntu 26.04 VM measurements reported here.
