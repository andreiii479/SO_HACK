# Details

Supporting measurements for [the report](REPORT.md). Workload modifications used in experiments were made on copies.

## 1. `futex` calls in `cpu-intensive` shm

The unpinned SHM consumer made **50,582 `futex` calls**. To investigate, we pinned each process to a different core and repeated each configuration with `strace -c`.

| Producer core | Consumer core | Producer time | Consumer time | Buffer found empty | `futex` calls (`strace`) |
| ------------- | ------------- | ------------: | ------------: | -----------------: | -----------------------: |
| fast | slow | 38.3 s | 59.5 s | 0 | 0 |
| slow | fast | 54.6 s | 54.1 s | 1.29 billion times | 24278 |

A fast consumer repeatedly locks the mutex to check an empty buffer. Of 8,700 wait attempts, 8,675 returned immediately because the lock had already changed. The consumer slept only 25 times, for 0.07 ms in total. CPU placement and tracing both affect contention.

## 2. Calling `fsync` less often

In the SHM I/O consumer, **10,001 flushes accounted for 96.8% of syscall time**. For the UNIX consumer on the laptop, flushing every 10 updates reduced median runtime from 2,906 to 391 ms across five runs. Updates since the last flush remain at risk if power fails.

On the Ubuntu 26.04 VM, `experiments/fsync.sh` varied the flush interval with `LD_PRELOAD`. Values are medians with the range across five runs.

<!-- table: fsync (made by tables.sh) -->
| The log is flushed | Run time (ms) | In `fsync` (ms) | The rest (ms) |
| ------------------ | ------------: | -------------: | ------------: |
| every update (original) | 4850 (4724-4888) | 4733 (4615-4777) | 111 (109-117) |
| every 10 updates | 517 (504-526) | 490 (477-499) | 27.3 (26.9-28.3) |
| only at the end | 16 (15.9-16.5) | 2.4 (2.4-3) | 13.5 (13.5-13.7) |
<!-- end -->

Flushing only at the end saved **4.83 s**, close to the **4.73 s** spent in `fsync` in the baseline. The remaining runtime also fell. We did not isolate the cause of that smaller change.

## 3. Message latency and queue length

The I/O consumers logged the age of each update. The SHM producer filled its buffer during the runner’s startup delay. Removing the first 101 updates reduced SHM p99 from **627.9 to 38.8 ms**. Socket producers waited in `accept` before sending.

<!-- table: latency (made by tables.sh) -->
| IPC | Median | p99 | Maximum |
| --- | -----: | --: | ------: |
| shm | 28.3 ms | 627.9 ms | 660.8 ms |
| shm, without the first 101 updates | 28.3 ms | 38.8 ms | 41.5 ms |
| unix | 49.2 ms | 83.0 ms | 91.2 ms |
| net | 1497 ms | 2859 ms | 2885 ms |
<!-- end -->

## 4. Comparison with `strace`

Both tools captured startup. Across the six market-data programs, per-syscall counts and errors matched. For the SHM I/O consumer, only the timing-sensitive `futex` count differed.

| Call | Observer | `strace` |
| ---- | -------: | -------: |
| `fsync` | 10001 | 10001 |
| `write` | 10066 | 10066 |
| `futex` | 9906 | 11921 |
| the other 19 calls | 41 | 41 |
| errors, without `futex` | 2 | 2 |

## 5. The mutex bug

The SHM producer initialized a mutex shared by two processes with process-private attributes. An unlock could leave the other process asleep in `FUTEX_WAIT_PRIVATE`. Setting `PTHREAD_PROCESS_SHARED` corrected the initialization.

| Version | Extra load | Runs | Hung | Crashed | No failure |
| ------- | ---------- | ---: | ---: | ------: | ---------- |
| original | no | 5 | 0 | 0 | 5 (finished) |
| original | yes | 18 | 12 | 6 | 0 |
| fixed | yes | 18 | 0 | 0 | 18 (stopped after 45 s) |
| fixed | yes | 3 | 0 | 0 | 3 (finished) |

Of the 21 trials with the fix under load, **18 were stopped after 45 seconds** and **three ran to completion**. The capture from the Ubuntu 26.04 VM shows the original workload blocked in `futex` from second 76 onward. [Captured wait](submission/results/experiments/hang.json)

## 6. Bonus measurements

### 6.1. Per-syscall breakdown

On syscall exit, the observer records the count, errors, elapsed time and duration bucket by syscall number. In the SHM I/O consumer’s second sample, **3,466 `fsync` calls took 955,578 µs** and **3,469 `futex` calls took 5,065 µs**.

![The calls that are frequent are not the ones that take time](submission/plots/calls-vs-time.png)

### 6.2. Message latency and queue length

We estimated queue length from median message age × processing rate, using the consumer’s second-sample flush rate. The SHM estimate excludes the 101 startup updates described in §3. Its estimated **98 updates** fit the **100-slot** buffer.

<!-- table: queue (made by tables.sh) -->
| IPC | Median latency | p99 | Updates per second | Estimated queue |
| --- | -------------: | --: | -----------------: | --------------: |
| shm | 28.3 ms | 38.8 ms | 3466 | 98 |
| unix | 49.2 ms | 83.0 ms | 3467 | 171 |
| net | 1497 ms | 2859 ms | 3472 | 5199 |
<!-- end -->

### 6.3. Comparison with `strace -c`

Separate runs of the SHM I/O consumer agreed on **10,001 flushes and 10,066 writes**. See the [full comparison](#4-comparison-with-strace).

### 6.4. Time accounting

Scheduler events split each thread’s lifetime into running, runnable and blocked time. One SHM I/O consumer sample contained **87.905 ms on CPU, 10.210 ms runnable and 902.482 ms blocked in `fsync`**. Open waits contribute to the current interval.

![Where the time of each program goes](submission/plots/time.png)

### 6.5. Waits and calls that have not ended

A BPF iterator finds threads already waiting at attachment. In `tests/private-mutex.sh`, the observer reported **zero completed calls** and **3,003.502 ms in `FUTEX_WAIT_PRIVATE`**. For calls already in progress at attachment, reported age is a lower bound.

### 6.6. Who ended each wait

The `sched_waking` handler records the waking task or interrupt context. Completed waits are charged at their full duration, so a wait spanning several samples can exceed one second in the sample where it ends.

| Program | Blocked in | Woken by | Waits | Time |
| ------- | ---------- | -------- | ----: | ---: |
| producer | `futex` | `io-shm-consumer` | 9910 | 3.20 s |
| consumer | `fsync` | `jbd2` (the ext4 journal) | 10000 | 2.50 s |
| consumer | `fsync` | `interrupt` | 9994 | 0.11 s |

Together, the main waits form a chain. Each arrow means "waits for". The producer and the consumer were captured in separate runs.

```text
producer ── futex, 3.20 s ──> consumer ── fsync, 2.50 s ──> jbd2 (the ext4 journal)
```

### 6.7. A test with a known answer

`tests/known-answer.sh` compares scheduler measurements with the test program’s own clocks during computation, sleep and CPU contention. The one- and two-thread tests passed the **1% tolerance**. [Recorded measurements](submission/results/experiments/known-answer.txt)

### 6.8. CPU time per message

A four-CPU **Ubuntu 26.04 VM** supplied the figures below. For each syscall type, CPU time per message is (elapsed time − blocked time − runnable time) / 10,000 updates.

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

### 6.9. Extra CPU load

`experiments/competitor.sh` alternated five runs per condition on the Ubuntu 26.04 VM. A busy competitor on the same core added **4,775 ms of runnable wait** to the median TCP consumer run.

<!-- table: competitor (made by tables.sh) -->
| Condition | Run time (ms) | On-CPU (ms) | Waiting for a CPU (ms) | Blocked (ms) |
| --------- | ------------: | ----------: | ---------------------: | -----------: |
| alone | 4709 (4678-4710) | 4708 (4677-4709) | 0.1 (0.1-0.2) | 0.6 (0.5-1.5) |
| with a competitor | 9552 (9510-9557) | 4774 (4754-4777) | 4775 (4753-4777) | 0.5 (0.5-0.5) |
<!-- end -->

![Run time with and without a competitor](submission/plots/competitor.png)

### 6.10. Overhead of the observer

`experiments/overhead.sh` alternated ten runs per condition on the same cores. The synthetic loop measures cost per call. The workload table shows end-to-end runtime, with median and range.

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

### 6.11. Steady rate and bursts

On the laptop, `experiments/bursts.sh` sent **1,000 updates/s**, either evenly spaced or in two bursts of 500 per second. Latency starts at the scheduled send time, including producer backlog. The table summarizes five runs per condition.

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

![Latency of each update](submission/plots/bursts.png)

## Capture totals

Each row covers one run including startup. The CPU/SHM workload processes 50,000 values with more Collatz work per value. The CPU socket variants process 10,000.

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
