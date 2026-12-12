# Details

The longer tests behind [REPORT.md](REPORT.md).

All tests that change a workload were run on copies of it.

## 1. `futex` calls in `cpu-intensive` shm

We expected a program that only computes to make very few system calls, but the observer counted 50606 `futex` calls in the shm consumer.

**How we tested it.** We pinned copies of the workload to the two types of cores and counted how often the consumer found the buffer empty. Each arrangement was run once normally and once with `strace -c`, to count the `futex` calls:

| Producer core | Consumer core | Producer time | Consumer time | Buffer found empty | `futex` calls (`strace`) |
| ------------- | ------------- | ------------: | ------------: | -----------------: | -----------------------: |
| fast | slow | 38.3 s | 59.5 s | 0 | 0 |
| slow | fast | 54.6 s | 54.1 s | 1.29 billion times | 24278 |

**What it shows.**

* **Slow consumer:** it is always behind, so there is always a value waiting. The two processes almost never want the lock at the same time.
* **Fast consumer:** it catches up with the producer. It does not sleep while the buffer is empty, but locks and unlocks the mutex in a loop to check for new values. The two processes often want the lock at the same time, so one makes a `futex` call to wait and the other one to wake it.

**The waits are very short.** The time accounting shows that the consumer was blocked in `futex` for only 0.06 ms in the whole run, and the producer for 0.07 ms. Most waits therefore end immediately, probably because the lock was released in the meantime: 8478 of the consumer's `futex` calls returned an error.

**The observed run** was not pinned, but it looks like the second case: after startup, the consumer made no calls until the third second, then about 1000 per second, as if it had caught up with the producer.
The exact number depends on timing, which `strace` changes, so 24278 and 50606 are not directly comparable.

The run times of the three `cpu-intensive` variants cannot be compared, because they do not do the same work:

| Variant | Values | `COLLATZ_BATCH` |
| ------- | -----: | --------------: |
| shm | 50000 | 5000 |
| unix, net | 10000 | 3000 |

## 2. Calling `fsync` less often

The breakdown of the `io-intensive` shm consumer, for the whole run:

| Call | Count | Average | Share of system call time |
| ---- | ----: | ------: | ------------------------: |
| `fsync` | 10001 | 275 us | 96.0% |
| `write` | 10066 | 10 us | 3.4% |
| `futex` | 9901 | 1.4 us | 0.5% |

All 7 calls slower than 1 ms are `fsync`. So are all the calls in the `<1ms` bucket except two from program startup (`execve` and one `openat`).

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

* Without the `fsync` after each update, the run time drops by 97%. This is close to what the observer measured for the same consumer in another run: 95% of the run time was spent in `fsync` calls.
* Each flush costs about 0.3 ms, whether it saves 1 update or 100. The number of flushes matters, not the amount of data, so `fdatasync` does not help.
* Flushing every 1000 updates is as fast as flushing only at the end. The difference between them is too small to matter.
* The cost is safety: if the system crashes or loses power, the updates written after the last flush can be lost. Flushing every 10 updates is already 7 times faster and risks only a few updates.

## 3. Message latency and queue length

The producer stores a timestamp in each update, and the `io-intensive` consumers write the latency to `updates.log`:

| IPC | Median | p99 | Maximum |
| --- | -----: | --: | ------: |
| shm | 27.7 ms | 505.4 ms | 535.7 ms |
| shm, without the first 101 updates | 27.7 ms | 40.4 ms | 43.4 ms |
| unix | 48.0 ms | 80.6 ms | 90.0 ms |
| net | 1421 ms | 2778 ms | 2804 ms |

The first 101 shm updates wait about 0.5 s only because `run.sh` starts the consumer 0.5 s after the producer, which has already filled the buffer. The socket producers wait for the consumer in `accept` before they send anything.

**The queue estimate** is the median latency multiplied by the updates per second (the `fsync` calls in second 2 of the consumer results). The two numbers come from different runs, because `updates.log` is overwritten by every run.

* **shm:** 98 updates, which matches the shared buffer of 100.
* **unix:** 173 updates, held by the socket buffer.
* **net:** 5131 updates. The producer sends everything almost at once, so the queue starts near 10000 and drops to 0. The median update has about 5000 updates in front of it, and the last one waits 2.8 s.

## 4. Comparison with `strace`

Both the observer (with our `run.sh`) and `strace -f -c` include program startup.

`io-intensive` shm consumer:

| Call | Observer | `strace` |
| ---- | -------: | -------: |
| `fsync` | 10001 | 10001 |
| `write` | 10066 | 10066 |
| `futex` | 9901 | 11921 |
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
The time accounting was added after this test. It includes waits that have not ended, so it should show such a process as blocked in `futex`, but we have not repeated the hang with it.
