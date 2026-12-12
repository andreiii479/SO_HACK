# Details

The longer tests behind [REPORT.md](REPORT.md).

All tests that change a workload were run on copies of it.

## 1. `futex` calls in `cpu-intensive` shm

We expected a program that only computes to make very few system calls, but the observer counted 50582 `futex` calls in the shm consumer.

**How we tested it.** We pinned copies of the workload to the two types of cores and counted how often the consumer found the buffer empty. Each arrangement was run once normally and once with `strace -c`, to count the `futex` calls:

| Producer core | Consumer core | Producer time | Consumer time | Buffer found empty | `futex` calls (`strace`) |
| ------------- | ------------- | ------------: | ------------: | -----------------: | -----------------------: |
| fast | slow | 38.3 s | 59.5 s | 0 | 0 |
| slow | fast | 54.6 s | 54.1 s | 1.29 billion times | 24278 |

**What it shows.**

* **Slow consumer:** it is always behind, so there is always a value waiting. The two processes almost never want the lock at the same time.
* **Fast consumer:** it catches up with the producer. It does not sleep while the buffer is empty, but locks and unlocks the mutex in a loop to check for new values. The two processes often want the lock at the same time, so one makes a `futex` call to wait and the other one to wake it.

**They almost never sleep.** The consumer made 8700 `FUTEX_WAIT` calls, but 8675 of them returned an error immediately, because the lock had changed in the meantime. It slept only 25 times, for 0.07 ms in the whole run, and the producer 7 times, for 0.05 ms.

**The observed run** was not pinned, but it looks like the second case: after startup, the consumer made no calls until the third second, then about 1100 per second, as if it had caught up with the producer.
The exact number depends on timing, which `strace` changes, so 24278 and 50582 are not directly comparable.

The run times of the three `cpu-intensive` variants cannot be compared, because they do not do the same work:

| Variant | Values | `COLLATZ_BATCH` |
| ------- | -----: | --------------: |
| shm | 50000 | 5000 |
| unix, net | 10000 | 3000 |

## 2. Calling `fsync` less often

The breakdown of the `io-intensive` shm consumer, for the whole run:

| Call | Count | Average | Share of system call time |
| ---- | ----: | ------: | ------------------------: |
| `fsync` | 10001 | 275 us | 96.8% |
| `write` | 10066 | 7 us | 2.6% |
| `futex` | 9906 | 1.5 us | 0.5% |

All 9 calls slower than 1 ms are `fsync`. So are all the calls in the `<1ms` bucket except two from program startup (`execve` and one `openat`).

**How we tested it.** If `fsync` is the bottleneck, calling it less often should make the consumer much faster.
We used copies of the `io-intensive` unix consumer that differ only in how they call `fsync` (10000 updates, log file on the same disk, median of 5 runs):

| When the log is flushed | Run time | Speedup |
| ----------------------- | -------: | ------: |
| every update (original) | 2906 ms | 1x |
| every update, with `fdatasync` | 2885 ms | 1x |
| every 10 updates | 391 ms | 7x |
| every 100 updates | 119 ms | 24x |
| every 1000 updates | 79 ms | 37x |
| only at the end | 82 ms | 35x |

**What it shows.**

* Without the `fsync` after each update, the run time drops by 97%. This is close to what the observer measured for the same consumer in another run: 96% of the run time was spent in `fsync` calls.
* Each flush costs about 0.3 ms, whether it saves 1 update or 100. The number of flushes matters, not the amount of data, so `fdatasync` does not help.
* Flushing every 1000 updates is as fast as flushing only at the end. The difference between them is too small to matter.
* The cost is safety: if the system crashes or loses power, the updates written after the last flush can be lost. Flushing every 10 updates is already 7 times faster and risks only a few updates.

**Can the observer predict this?** If it says how long a program is in `fsync`, we also know how much time we can save. `experiments/fsync.sh` checks this in the Ubuntu 26.04 virtual machine. It runs the original program with a small library loaded before it (`LD_PRELOAD`), which skips some of the `fsync` calls. Median of 5 runs, with the smallest and the largest:

<!-- table: fsync (made by tables.sh) -->
| The log is flushed | Run time (ms) | In `fsync` (ms) | The rest (ms) |
| ------------------ | ------------: | -------------: | ------------: |
| every update (original) | 4850 (4724-4888) | 4733 (4615-4777) | 111 (109-117) |
| every 10 updates | 517 (504-526) | 490 (477-499) | 27.3 (26.9-28.3) |
| only at the end | 16 (15.9-16.5) | 2.4 (2.4-3) | 13.5 (13.5-13.7) |
<!-- end -->

* **Time saved:** the observer predicts 4.73 s (all the time in `fsync`). Without the `fsync` after each update, the program is 4.83 s faster, so the prediction is 2% too low.
* **Time left:** the prediction is wrong. It would be 111 ms, but the program needs only 16 ms. Probably each wait also slows down the code around it, but we did not measure why.

## 3. Message latency and queue length

The producer stores a timestamp in each update, and the `io-intensive` consumers write the latency to `updates.log`:

<!-- table: latency (made by tables.sh) -->
| IPC | Median | p99 | Maximum |
| --- | -----: | --: | ------: |
| shm | 28.3 ms | 627.9 ms | 660.8 ms |
| shm, without the first 101 updates | 28.3 ms | 38.8 ms | 41.5 ms |
| unix | 49.2 ms | 83.0 ms | 91.2 ms |
| net | 1497 ms | 2859 ms | 2885 ms |
<!-- end -->

The p99 is a measured value: the smallest one that is at least as large as 99% of the values.

The first 101 shm updates wait about 0.6 s only because `run.sh` starts the producer 0.5 s before the consumer, then also has to attach the observer. Until then, the producer has already filled the buffer. The socket producers wait for the consumer in `accept` before they send anything.

**The queue estimate** is the median latency multiplied by the updates per second (the `fsync` calls in second 2 of the consumer results). Both numbers come from the same run.

* **shm:** 98 updates, which matches the shared buffer of 100.
* **unix:** 171 updates, held by the socket buffer.
* **net:** 5199 updates. The producer sends everything almost at once, so the queue starts near 10000 and drops to 0. The median update has about 5000 updates in front of it, and the last one waits 2.9 s.

## 4. Comparison with `strace`

Both the observer (with our `run.sh`) and `strace -f -c` include program startup.

`io-intensive` shm consumer:

| Call | Observer | `strace` |
| ---- | -------: | -------: |
| `fsync` | 10001 | 10001 |
| `write` | 10066 | 10066 |
| `futex` | 9906 | 11921 |
| the other 19 calls | 41 | 41 |
| errors, without `futex` | 2 | 2 |

The number of `futex` calls depends on timing: a call is needed only if the other process is sleeping or must be waited for, and `strace` changes the timing by stopping the process at every call.

For `market-data`, both tools report the same number of calls for every system call, and the same errors:

| IPC | Role | Calls | Errors |
| --- | ---- | ----: | -----: |
| shm | consumer | 40 | 2 |
| shm | producer | 45 | 2 |
| unix | consumer | 139 | 2 |
| unix | producer | 149 | 3 |
| net | consumer | 139 | 2 |
| net | producer | 148 | 2 |

## 5. The mutex bug

`cpu-intensive/shm/producer.c` initialized a mutex used by two processes with default attributes:

```c
pthread_mutex_init(&cb->mutex, NULL);
```

By default, a mutex is private to one process. This had two effects:

* **Hang:** a process sleeps in `FUTEX_WAIT_PRIVATE`, and the unlock from the other process never wakes it.
* **Crash:** for a private mutex in a process with a single thread, glibc skips the atomic instruction. Both processes can then hold the lock, and a glibc assertion stops one of them.

We tested copies of the workload, with busy loops on the same CPUs as extra load:

| Version | Extra load | Runs | Hung | Crashed | No failure |
| ------- | ---------- | ---: | ---: | ------: | ---------- |
| original | no | 5 | 0 | 0 | 5 (finished) |
| original | yes | 18 | 12 | 6 | 0 |
| fixed | yes | 18 | 0 | 0 | 18 (stopped after 45 s) |
| fixed | yes | 3 | 0 | 0 | 3 (finished) |

The fix is to set `PTHREAD_PROCESS_SHARED` with `pthread_mutexattr_setpshared()`.
We then ran the fixed workload itself twice with the same kind of extra load and once without. All three runs finished, with all 50000 values consumed.

**What the observer shows for a hung run.** The blocked `futex` never returns, so it is never counted: the run shows 0 calls per second, exactly like a normal run in which the processes never compete for the lock.
The time accounting was added after this test. In a small program with the same mistake (`tests/private-mutex.sh`), it shows the process blocked in `futex` for the whole second, every second.

Later, `experiments/hang.sh` captured the original workload with the time accounting, in the Ubuntu 26.04 virtual machine. The first run finished and the second one hung. The capture (`results/experiments/hang.json`) shows the moment: the process uses the CPU until second 76, then it is blocked in `futex` until the end of the capture.
