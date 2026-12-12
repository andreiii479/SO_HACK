# Bonus plan

Working notes for the team, updated on 2026-12-12 after an external review. Not part of
the submission.

## Main idea

**An observer that tells you why a process is slow, not only which calls it made.**

The question for the presentation: *the process made 0 system calls in the last second. Is
it computing, waiting for a CPU, or blocked?*

* First prove that the measurements are correct, then use them to explain a real slowdown.
* Most teams will probably add separate counters from the README list. The bonus is
  capped at 30 points, so one more counter adds little.
* The other 90 points (50 observer, 30 analysis, 10 code quality) come first.

## Where we are

The review looked at `9c52e79` (`branch_john`, the WSL copy), which is older than this one:

| Review point | Current version |
| ------------ | --------------- |
| `results/` untracked, `REPORT.md` and `plot.sh` missing | Solved: all are in `232312e`, merged into `origin/main` (`bab4681`) |
| The verifier rejects `on_sys_exit` | Fixed in `232312e` (the mask in `syscall_slot()`). Loads on the laptop and in the VM |
| Known errors are counted twice | Fixed in `232312e` |
| The PID filter fails in WSL | Fixed (step 1), tested in a PID namespace, not in WSL |
| Three states per thread | Done, but not checked against a known answer (step 2) |
| Call in progress, `futex` operation | **Half done:** it shows the current wait, not the age of the call (step 3) |

Already done and in the report:

| Item | Where |
| ---- | ----- |
| Per-syscall breakdown | `REPORT.md` 7.1 |
| Message latency and queue length | `REPORT.md` 7.2 |
| Comparison with `strace -c` | `REPORT.md` 7.3 |
| Time accounting (1) and its chart (3) | `REPORT.md` 7.4, `plots/time.png` |
| Waits that have not ended (2, first half), with the `futex` operation (19) | `REPORT.md` 7.5, `tests/private-mutex.sh` |
| Name the waker (22) | `REPORT.md` 7.6 |
| Bug found in the `cpu-intensive` shm workload | `REPORT.md` 8 |
| Other plots | `plot.sh`, `plots/` (not in the report yet) |

## What we can claim

* **Measured:** we have the data, from the current observer or from a finished test.
* **To reproduce:** measured once, with an older version, or with files that are not in the
  repository.
* **Hypothesis:** expected, not measured. Do not present it as a result.

| Claim | Status | Evidence, or what is missing |
| ----- | ------ | ---------------------------- |
| The 18 captures are consistent | Measured | In each file, the histogram, the breakdown and the totals agree; 0 unmatched exits, 0 start failures |
| The table in `REPORT.md` 4 matches the captures | Measured | 18 of 18 rows |
| Each error is counted once | Measured | Total errors = sum over the system calls, in all 18; `close-errors.sh` passes with the final version |
| The observer loads and works in Ubuntu 26.04 | Measured | Linux 7.0, clang 21, in a clean VM made from the official Ubuntu image (not the course image): all tests and 18 captures |
| The three states add up to the elapsed time | Measured | 146 full intervals of the final captures: at most 0.012 ms from the lifetime of the thread |
| Each state is the **right** one | Measured | `known-answer.sh`: at most 0.1% from the clocks of the program |
| A competitor on the same core shows up as waiting for a CPU | Measured | `competitor.tsv`: 4.77 s of waiting explain 4.84 s of extra run time |
| The `io-intensive` consumers are blocked in `fsync` for about 90% of the run | Measured | 91% in the three captures |
| Those waits are ended by the ext4 journal | Measured | shm consumer: `jbd2` ended 10000 waits, 2.50 s of 2.61 s |
| The **storage device** causes the delay | Hypothesis | We do not measure what `jbd2` waits for (number 15) |
| With the log in RAM, the consumers finish in about 0.3 s | To reproduce | `FINDINGS.md` 4, one old test |
| `fsync` every 10 updates is 7 times faster | Measured | Laptop: median of 5 runs. `experiments/fsync.sh` repeats it without copies: 9 times faster in the VM |
| Time saved without `fsync` can be predicted (number 9) | Measured | 4.73 s predicted, 4.83 s saved. The time that is **left** cannot: 111 ms predicted, 16 ms measured |
| CPU cost per message (number 20) | Measured | `cost.tsv`, from captures in the VM |
| The cores decide the number of `futex` calls in `cpu-intensive` shm | To reproduce | One run per arrangement |
| A thread stuck on a private mutex is visible | Measured | `private-mutex.sh`: 3.0 s in `FUTEX_WAIT_PRIVATE`, 0 calls |
| The original workload fails under load: 12 hangs, 6 crashes in 18 runs | Measured | One hang is captured with the current observer (`hang.json`, 2nd run of `experiments/hang.sh`). The exact counts are from the old test |
| Without a queue, net is about 2 times slower than shm (number 18) | Measured | `bursts.tsv`, log on the disk: 11.0 us and 5.4 us |
| Latency grows in a burst, then recovers | Measured | `plots/bursts.png`; the same for all three mechanisms |
| The observer does not slow down a real workload | Measured | +1.2% and +0.1%, less than the spread between runs; worst case 0.12 us per call |

## To build, in order

"VM" is a clean Ubuntu 26.04 (Linux 7.0, clang 21), installed with the steps from `README.md`.

| Step | What | Done when | Status |
| ---- | ---- | --------- | ------ |
| 0 | Reconcile the two copies | Everything is committed | **For us:** commit and merge, at the end. The WSL copy was dropped |
| 1 | Accept the observer | `close-errors.sh` finds exactly 5 and 5, on the laptop and in the VM | Done on the laptop and in the VM, also inside a PID namespace |
| 2 | 10. Test program with a known answer | The three phases are told apart, within the tolerance | Done: `tests/known-answer.sh`, about 0.1% difference |
| 3 | 2. The age of the call in progress, with 20. Cost per message | Age, blocked time and CPU wait are separate numbers | Done: `current_call`, `runnable_in_ms`, `alive_ms`; `experiments/cost.sh` |
| 4 | 23. Competitor on the same core | One chart with both conditions | Done: `experiments/competitor.sh`, `plots/competitor.png` |
| 5 | 5. Overhead, with 21. Worst-case overhead | Median and spread, with and without the observer | Done: `experiments/overhead.sh` |
| 6 | 24. One check command, then the final captures and the report | It passes on the committed files | Done: final captures made on the laptop, `check.sh` passes, numbers in the text updated |
| 7 | 18. Constant rate, then bursts, only if time remains | One chart | Done: `experiments/bursts.sh`, `plots/bursts.png` |

* Step 3 is the last one that changes the observer. Overhead (5) and the final captures (6)
  must come after it.
* The items keep their numbers, so the sections below are not in build order. Numbers 7 and
  above are in [More ideas](#more-ideas).
* **If time is short:** skip 7, then 4. Never skip 6.
* **Postponed:** the live view (4), the wakeup chain (6), ring buffer alerts (13) and two
  processes at once (17), which only the live view needed.
* **Small extras:** 7, 8, 9 and 11, when they fit.
* **Not planned:** 12, 14, 15 and 16.

### Step 0. Reconcile the two copies

The final results come from the laptop copy. The 18 captures were made on 2026-12-12 at 15:55
with `./run-all.sh`, before the code was committed, so `results/origin.txt` says "uncommitted
changes: yes". To check that the commit has the same observer, `git hash-object` must give
`0bf3777` (`main.c`), `e1838af` (`observer.bpf.c`) and `465c9c2` (`observer.h`).

* [x] Commit the observer, the captures, the plots and `REPORT.md`.
* [x] Commit `DETAILS.md` too. It was left out, so the committed version still has the numbers
  of the old captures, while `REPORT.md` has the new ones.
* [ ] At the end: commit the new work, then merge `branch` into `main` (tried on 2026-12-12: no conflicts).
* Dropped, not needed (2026-12-12): in the WSL copy, first move `results/` out of the repository and save any other local
  work. Then merge `origin/main`. Git refuses to merge over untracked files.
* [x] Keep `FINDINGS.md` out of the submission (ignored in `.git/info/exclude`, only in this copy): it says that `market-data` has
  no data and that the mutex fix is not applied. Both are outdated.
* [x] Do not commit the three `updates.log` files: every run overwrites them (in `.gitignore`).

### Step 1. Accept the observer

* [x] VM: `close-errors.sh`, `private-mutex.sh` and `known-answer.sh` pass.
* [x] The laptop's kernel (6.14.0-37), in a small VM: the same three tests pass with the final
  version.
* [x] The laptop: `./check.sh` passes, tests included (2026-12-12, after `./run-all.sh`).
* WSL: dropped, not needed (2026-12-12).
* [x] Build and load in the VM (Ubuntu 26.04). Its kernel and clang are newer than ours, and
  the verifier can reject there what it accepts here.
* [x] Fix the PID filter, with the complete fix below. Tested with `unshare --pid`, not in WSL.

**The PID filter.** `is_target()` compares the PID from the command line with the one used by
the kernel. They are equal only in the root PID namespace, so in WSL and in containers the
observer prints zeros, with no error.

* **At least:** stop with an error if `scan_threads` finds no thread. This also covers a PID
  that does not exist.
* **Complete fix (done):** pass the PID to the `iter/task` link
  (`bpf_iter_link_info.task.pid`). The kernel looks it up in the namespace of the observer,
  and the program can read the real `task->tgid`.
* **Trap:** until then `target_tgid` would be 0, which is also the `tgid` of the idle tasks.
  The programs must ignore 0.
* To reproduce it without WSL, run the test inside `sudo unshare --pid --fork --mount-proc`.

### 1. Time accounting

Done. Each second of a thread is split into three states:

* **on-CPU**
* **waiting for a CPU** (runnable)
* **blocked**, with the system call it is blocked in (for example `fsync`)

It covers several README items at once (CPU time, context switches, runnable delay, off-CPU
time), and the three parts must add up to the elapsed time.

### 2. Calls still in progress

**Done:** `current_wait` shows how long the thread has been blocked, and the `futex`
operation with its `PRIVATE` flag.

**Also done (step 3):** `current_call`. The text below explains why it was needed.

`current_wait` is the age of the current **wait**, not of the **call**. A call that sleeps
several times starts again from 0 each time (`fsync` sleeps twice per call in our captures),
and a call that waits for a CPU is not shown at all. Goal (made-up numbers):

```text
in fsync for 5.9 ms: blocked 5.6 ms, waiting for a CPU 0.2 ms, on-CPU 0.1 ms
```

* `syscall_start` already has the entry time. Add two counters to `struct thread_time`,
  reset them in `sys_enter`, and add the blocked and runnable time of that call to them.
* Show the call in every state, not only when the thread is blocked.
* Also split the runnable time by system call, like `blocked_in_ms`. Number 20 needs it.
* **Trap:** for a call that began before the observer, the entry time is unknown. Show the
  time since attaching, marked as a minimum.
* **Trap:** such a call is in `unmatched_exits` when it ends, and its error is counted only
  in the total. The two error counts must be equal only if `unmatched_exits` is 0.

### 3. Stacked chart for the report

Done (`plots/time.png`): one bar per program, so one image compares all 18 runs.

### 4. Live terminal view (postponed)

The observer keeps printing JSON: the assignment asks for it, and `run.sh` and
`plot.sh` need it. A separate script reads the JSON and redraws every second:

```console
sudo ./bazel-bin/observer/observer <PID> | ./live.sh
```

Example (made-up numbers):

```text
producer  [#.......................................]   2% on-CPU
          [........................................]   0% waiting for CPU
          [#######################################.]  98% blocked: futex
          woken by: consumer

consumer  [###.....................................]   7% on-CPU
          [........................................]   1% waiting for CPU
          [#####################################...]  92% blocked: fsync

VERDICT: the disk is the bottleneck (producer <- consumer <- fsync)
```

* The observer stays simple.
* The script can also replay a saved `results/*.json` file, as a backup if the live
  demo fails.
* Two processes at once need number 17, and `woken by` needs number 22.
* The chain in the verdict needs number 6, which is not planned. Without it, show a simple
  verdict (`blocked in fsync`).
* No web dashboard: it takes hours and does not show operating systems knowledge.

### 5. Overhead of the observer

Alternate runs with and without the observer (A B A B ...), at least 10 of each, so that a
change in the system affects both. Report the median and the spread of the run time.

* **Real workloads:** `io-intensive` unix (many calls and context switches) and
  `cpu-intensive` net (8 s on the CPU).
* **Worst case:** the loop of system calls from number 21.
* Add `strace` as a third condition for comparison.
* Use the same cores in every run, and the observer from step 3, not an older one.

### 6. Who ended the wait

Watch the producer and the consumer together, and record which process woke the blocked
one. The goal is a chain: `producer <- consumer <- fsync <- disk`.

The first half is done: naming the waker (number 22). The chain is postponed.

## More ideas

Each one answers a question that `REPORT.md` leaves open, or supports the main idea.

| # | Item | Size | README item |
| - | ---- | ---- | ----------- |
| 7 | Bytes per call | small | I/O activity |
| 8 | Latency percentiles and latency over time | small | application metrics, plots |
| 9 | Predict the speedup, then check it | small | - |
| 10 | Test program with a known answer | small | comparison with existing tools |
| 11 | Batched TCP variant | small | new scenarios |
| 12 | CPU migrations and time per core | small, after 1 | CPU migrations |
| 13 | Alerts with evidence | large, after 1 | latency alerts, ring buffer, slowest calls |
| 14 | What the process does on the CPU | large | stack traces |
| 15 | Block I/O latency | large | block I/O latency |
| 16 | Command line options | small | command line options |
| 17 | Producer and consumer in the same run | medium | several processes at once |
| 18 | Paced producer, then bursts | small | new scenarios |
| 19 | `futex`: wait or wake, private or shared | small | - |
| 20 | Cost per message | small | - |
| 21 | Worst-case overhead | small, extends 5 | overhead of the observer |
| 22 | Name the waker, without the chain | small, after 1 | - |
| 23 | Competitor on the same core | small | extra CPU load |
| 24 | One check command | medium | a script for the results |

### 7. Bytes per call

Add up the successful return values of the calls that move data, and report the bytes,
the operations and the average bytes per call.

* It answers the first question of the assignment with one number. From the code, we
  expect 4 bytes per call for `cpu-intensive` net and about 4000 for unix.
* Show data calls separately from calls on the log file and on `stdout`.

### 8. Latency percentiles and latency over time

No new eBPF code: `updates.log` already has the latency of all 10000 updates.

| `io-intensive` | Median | p99 | Max |
| -------------- | -----: | --: | --: |
| shm | 27.9 ms | 40.5 ms (502.5 ms with the first 100 updates) | 534.8 ms |
| unix | 47.3 ms | 81.3 ms | 96.3 ms |
| net | 1471.6 ms | 2856.3 ms | 2882.8 ms |

* Plot the latency against the update number. For net it grows all the time (0.2 ms, then
  621 ms at update 2001 and 2330 ms at update 8001). For shm it stays at about 27 ms.
* **Trap:** the first 101 shm updates wait about 0.5 s only because `run.sh` starts the
  consumer 0.5 s after the producer. Leave them out, and say so.

### 9. Predict the speedup, then check it

If the observer says how much time is lost in `fsync`, it also predicts how much time we
would save without it. We already have the numbers for the `io-intensive` unix consumer:

* predicted: 2.73 s spent in `fsync` (`results/io-intensive-unix-consumer.json`)
* measured: 2.82 s saved by flushing only at the end (2906 ms - 82 ms, `REPORT.md` 7.1)

The difference is about 3%, but the two numbers come from different runs. Repeat both in
the same session before using them in the report.

### 10. Test program with a known answer

One program with three phases, pinned to one core, and a script like the other tests:

| Phase | What it does | Expected |
| ----- | ------------ | -------- |
| compute | a loop, 3 s | almost only on-CPU |
| sleep | `clock_nanosleep`, 3 s | almost only blocked, in `clock_nanosleep` |
| compete | the same loop, with another one on the same core | about half on-CPU, half waiting for a CPU |

* The program measures its own CPU time (`CLOCK_THREAD_CPUTIME_ID`) and elapsed time, so the
  observer is compared with a second source. `perf sched timehist` can be a third one.
* **Sum of the states:** accept 2 ms in the first interval of a run and 0.1 ms in the others.
  The captures show at most 1.5 ms and 0.008 ms. The first one is larger because the
  interval starts just before the observer looks for the existing threads.
* **Each phase:** start with 5% and adjust it after the first runs. Explain the final value.
* **Intervals in which a thread starts or ends:** the sum must match the time it was alive,
  not the whole second. Add `alive_ms`, computed from the start and the end of the thread.
  If it were computed from the states, the check would prove nothing.
* **Open states:** the sleep must be visible in every sample, not only when it ends.
* Repeat with two threads: the sum must be twice the elapsed time.

### 11. Batched TCP variant

`io-intensive/net-sock-iovec` came with the assignment and is built by Bazel
(`net-iovec-producer`, `net-iovec-consumer`), but `run.sh` does not run it and our report
does not mention it. It sends up to 64 updates per call.

* It tests our claim that the difference comes from batching, not from TCP: the same
  protocol, with fewer calls.
* It should not finish much faster, because it still calls `fsync` for every update.
* **Trap:** it reads the clock once per batch, so its latency does not include the wait
  inside the batch. Do not compare it directly with the other variants.
* Batching also has a cost. The `cpu-intensive` unix producer sends everything at the end,
  so its consumer waits 6.7 s in `readv`.

### 12. CPU migrations and time per core

`REPORT.md` 5.1 says that the number of `futex` calls depends on the cores (fast or slow),
but the observed run was not pinned, so we only suppose which case it was. The time spent
on each core would confirm it. The data comes from the same `sched_switch` program as
number 1, plus `sched_migrate_task`.

**Trap:** this works only on the laptop. The VM does not show which cores are fast.

### 13. Alerts with evidence

With a threshold (for example 5 ms), send one event through a ring buffer for each slower
call, and explain it:

```text
ALERT fsync took 6.1 ms: blocked 5.9 ms, waiting for a CPU 0.2 ms, on-CPU 0.0 ms
```

(made-up numbers)

* It covers three README items with one feature.
* It explains the rare slow calls, which a histogram only counts. Were the few `fsync`
  calls over 1 ms slow because of the disk, or because the process waited for a CPU?
* Count the events that do not fit in the buffer, so losses are visible.

### 14. What the process does on the CPU

Sample the running code about 100 times per second (a `perf_event` program), and report
the share of time in each function, for example `collatz_cpu_work` or
`pthread_mutex_lock`.

* It removes the last limitation in `REPORT.md`, section 9: useful work and checking an
  empty buffer in a loop both look like a busy CPU.
* It is the only idea that says something new about `cpu-intensive`, where system calls
  take about 0.02% of the time.
* Use `bpf_get_stack()` with `BPF_F_USER_BUILD_ID` to find the function without reading
  `/proc`. Our binaries have a build ID and symbols.
* **Trap:** do not use uprobes on `pthread_mutex_lock`. The consumer found the buffer empty
  1.29 billion times in one run, so the probes would slow it down too much.
* **Trap:** hardware counters may be missing in the VM. Use the software CPU clock.

### 15. Block I/O latency

Measure the time from request issue to completion, to split `fsync` into disk time and
file system time. It would also give the last step of the chain in number 6.

**Trap:** another process (the ext4 journal) may issue the requests, so report them for
the whole device, not for our process.

### 16. Command line options

`-i` (interval), `-d` (duration) and `-o` (output file). Easy, but it does not make us
different from other teams. Shorter intervals would help with `io-intensive`, where a run
has only 4 or 5 samples.

### 17. Producer and consumer in the same run

`run.sh` starts both programs but observes only one, so the producer and consumer results
of a workload come from different runs. This matters most for `cpu-intensive` shm, where
the number of `futex` calls changes from run to run (`REPORT.md` 5.1).

* The example in number 4 and the chain in number 6 both need it.
* Replace `target_tgid` with a small map of observed PIDs, keep separate counters for each
  process, and print one line per PID (the `pid` field already exists).
* **Trap:** `plot.sh` expects one process per file, so keep one output file per role.

### 18. Paced producer, then bursts

The `io-intensive` producers send everything at once, so the latency in `REPORT.md` 7.2
measures the queue, not the IPC mechanism. A real market data feed has a rate. Median
latency, in a quick test with copies of the workload (two runs each):

| Producer | shm | unix | net |
| -------- | --: | ---: | --: |
| everything at once (original) | 212-220 us | 300-302 us | 5631-5682 us |
| 1000 updates per second | 8.3-8.5 us | 8.5-9.4 us | 13.0-16.3 us |

* Without a queue, net goes from about 26 times slower than shm to less than 2 times.
* Next step: the same average rate, but in bursts. The latency should grow during each
  burst and then recover. Plot it as in number 8.
* **Trap:** the log file was in RAM for this test, so `fsync` was almost free. Repeat it on
  the disk before using the numbers.
* **Trap:** stay below what the consumers can process (about 3400 updates per second on the
  disk), or the queue comes back.
* Both versions must have the same average rate, the same number of messages and the same
  file system. Only the spacing changes.
* Add it as a new workload, because the original ones must not be modified.

### 19. `futex`: wait or wake, private or shared

`sys_enter` also gives the arguments of the call, and the second one of `futex` says what it
does. Save it next to the system call number.

* `REPORT.md` 7.1 says that the consumer's `futex` calls wake the producer, because they
  are short. In a test with `strace`, 93 of 3819 were waits: mostly true, but it is better
  to measure it.
* It shows the cause of the bug in `REPORT.md` 8, not only the effect: the hung process is
  in `FUTEX_WAIT_PRIVATE`, and the fixed version never uses the private flag. Number 2
  could print `blocked in futex (FUTEX_WAIT_PRIVATE) for 14 s`, a good end for the demo.
* **Trap:** the private flag is normal between the threads of one process. It is wrong only
  for memory shared between processes. `bpf_find_vma()` may be able to check that (not
  tried).

### 20. Cost per message

The number of calls does not say how much they cost. The duration of a call includes two
kinds of waiting, so subtract **both** from the same calls: the blocked time and the time
spent waiting for a CPU.

The second one is not split by system call yet. We know only its total for the run, so for
now the CPU time is a range (current captures, 10000 messages each):

| Program | Call | Time in the calls | Blocked | Waiting for a CPU | CPU per message |
| ------- | ---- | ----------------: | ------: | ----------------: | --------------: |
| `cpu-intensive` net producer | `sendto` | 3.2 ms | 0 | at most 0.6 ms | 0.25-0.32 us |
| `cpu-intensive` unix producer | `writev` | 0.1 ms | 0 | not known | at most 0.01 us |
| `io-intensive` unix producer | `sendto` | 2719.6 ms | 2710.2 ms | at most 0.3 ms | 0.92-0.95 us |
| `io-intensive` shm consumer | `fsync` | 2781.0 ms | 2629.5 ms | at most 30.1 ms | 12.1-15.2 us |

* Batching makes each `cpu-intensive` value more than 20 times cheaper to send.
* Without the subtraction, `sendto` in `io-intensive` would seem to cost 272 us per update.
* Step 3 replaces the ranges with exact values.

### 21. Worst-case overhead

Number 5 will probably find no difference: `io-intensive` makes only about 30000 calls in
3 s. Even `strace`, which added about 5 us per call in a quick test, would add only about
0.15 s. So measure the cost per event too:

* A loop of `getppid` calls, with and without the observer. Without it, one call takes
  about 110 ns.
* `sudo sysctl kernel.bpf_stats_enabled=1`, then `sudo bpftool prog show`: the kernel
  reports the total time and the number of runs of each eBPF program. Set it back to 0 at
  the end.
* **Trap:** the programs start for the system calls and context switches of **all**
  processes, and only then check the PID. A busy machine pays more.

### 22. Name the waker, without the chain

Done (`REPORT.md` 7.6): a program on `sched_waking` saves the name of the process that ended
the wait. Nothing more is planned here.

### 23. Competitor on the same core

A controlled experiment: only one thing changes between the two conditions.

* Use the `cpu-intensive` net consumer, which is on the CPU for 100% of its 8 s. Same input,
  same core for the consumer, another core for the producer.
* In one condition, add a busy loop on the core of the consumer.
* At least 5 runs of each, alternated. Report the median and the spread of the waiting time
  and of the run time.
* Expected (hypothesis): the on-CPU time stays about the same, and the waiting time explains
  the extra run time.
* **Trap:** `run.sh` does not pin programs, and the laptop has two types of cores. Use the
  same core in every run, in a separate script.

### 24. One check command

`./check.sh` runs everything that can break after a merge:

1. The tests: `close-errors.sh`, `private-mutex.sh` and the one from number 10.
1. The 18 captures: all present, valid JSON, all fields, 0 start failures, histogram =
   breakdown = total, and the states add up (tolerance in number 10).
1. The table in `REPORT.md` 4 and the latency table, generated from the data, then `plot.sh`.
   It fails if the report is different.

* Add an option that skips the tests, because only they need root.
* Save the origin of the captures next to them: commit, uncommitted changes or not, kernel
  and date.
* The latencies come from `updates.log`, which the next run overwrites. Let `run.sh` save
  them in `results/`, from the same run as the consumer.
* Define the percentile in the script. For the same file, two usual definitions give a p99
  of 38.5 ms and 38.6 ms.

## Demo

Two parts. Both programs are ready, but there is no live view:

1. **Live, same result every time:** the program from number 10 computes on one core. Start
   the competitor and watch the waiting time go from almost 0 to about half. The system call
   count should stay 0 the whole time, which answers the main question.
1. **Saved capture of the real hang:** the original `cpu-intensive` shm workload, blocked in
   `futex`.

For the capture:

* The original file is in Git: `git show 93f3a4f^:cpu-intensive/shm/producer.c`. Add it as a
  separate workload, with another shared memory name.
* It needs extra CPU load: 0 failures in 5 runs without load, 18 in 18 with load. Of those,
  12 were hangs and 6 were crashes. Report them separately, and keep a hang.
* **The verdict we can prove:** "the thread was still in `FUTEX_WAIT_PRIVATE` at the end of
  the capture". Not "it would never wake up".
* **Backup:** `tests/private-mutex.sh` hangs every time, but it is our program, not the
  provided one.

## Technical traps

* **Map size:** `struct syscall_stats` has 28736 bytes. One more `__u64` per system call
  makes it 32832, over the 32768 limit for a per-CPU map value. Use a separate map for
  the scheduler data.
* **Process filter:** the normal `sched_switch` tracepoint gives thread IDs, not process
  IDs. Use `tp_btf/sched_switch`, which gives the `task_struct` (and its `tgid`).
* **Waits that are not finished:** add the time of the current state at every sample.
  Otherwise a hung process still shows 0.
* **Who woke the process:** use `sched_waking`, which runs in the context of the waker.
  `sched_wakeup` may run on another CPU.
* **Wakeups from interrupts:** the current process is only the one that was interrupted.
  Label these wakeups separately.
* **Busy loops:** time on the CPU is not always useful work. The `cpu-intensive` shm
  consumer can check an empty buffer in a loop and still look busy.

* **Cold cores:** an idle core of the laptop needs about 2 seconds of load to go from 2 to
  5 GHz. The first runs of the competitor test were 25% slower "alone" only because of this.
  The experiments now warm up both cores before every run.
* **`LIBBPF_OPTS`:** it may leave garbage in the padding of the structure, and libbpf then
  rejects it ("non-zero extra bytes"). `main.c` clears the structure itself.

## Skip

* Thread start and exit events: no workload creates threads.
* RSS, page faults, log levels: they do not help to explain these workloads.
* Full stack traces for slow calls: the split from step 3 says why a call was slow with less
  work.
* Several consumers: the shm workloads are written for one producer and one consumer, so
  we would need a new workload.

## Corrections in the report

With step 6, after the final captures:

* [x] **`fsync` and the disk.** We measured the time blocked in `fsync`, and that the ext4
  journal ends most of the waits. We did not measure the device. Change "the disk is the
  bottleneck" (Summary), "wait for the disk" (3), "the disk" and "confirmed in section 7.6"
  (7.4), and the label `fsync (disk)` in `plot.sh`.
  To keep the stronger claim, measure the block requests during the run (for example with
  `perf record -e block:block_rq_issue,block:block_rq_complete -a`) and repeat the test with
  the log in RAM.
* [x] **Latency.** `REPORT.md` 7.2 has only the median. Add both p99 values, which are in
  `DETAILS.md` 3: for shm, 502.4 ms for the whole run and 38.5 ms after startup. The rule:
  leave out the first 101 updates (100 in the buffer and one waiting for space), sent before
  `run.sh` starts the consumer. The sockets need no rule, because their producers wait in
  `accept`.
* [x] **The hang.** Use the verdict from [Demo](#demo) in 7.5 and 8.
* [x] **The mutex fix.** The organizers allowed it (section 8 says so), so the official captures
  use the fixed workload. `experiments/hang.sh` takes the original from Git.
* [x] **Each bonus:** what it does, how it was measured, a real example and the conclusion it
  supports. Only claims marked as measured in [What we can claim](#what-we-can-claim).
* [x] Remove the "To do before submitting" section.
